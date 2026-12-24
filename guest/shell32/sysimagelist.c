/*
 * the system image lists behind SHGetImageList and SHGFI_SYSICONINDEX.
 *
 * one table of icon sources is shared by every size, so an index means the same icon in every list. a new source adds
 * an image to every existing list, and a list made later is filled from the whole table. the first entries are the
 * old shell's stock icons, whose numbers are shell32's icon indexes.
 */
#include "shell32_private.h"
#include <mime/win32/commctrl.h>

#define LIST_COUNT 5
/* stock icons 0 to 17 sit at their own numbers, followed by the link arrow overlay. */
#define RESERVED 18
#define OVERLAY_ENTRY RESERVED
#define FIXED_ENTRIES (RESERVED + 1)
/* past this many entries, new sources show the plain document icon. */
#define MAX_ENTRIES 2048

typedef struct {
    SH_ICON_SOURCE Source;
    DWORD Hash;
} ENTRY;

typedef HIMAGELIST(WINAPI *CREATE_LIST)(int, int, UINT, int, int);
typedef int(WINAPI *REPLACE_ICON)(HIMAGELIST, int, HICON);
typedef BOOL(WINAPI *SET_OVERLAY)(HIMAGELIST, int, int);
typedef BOOL(WINAPI *SET_COUNT)(HIMAGELIST, UINT);
typedef HRESULT(WINAPI *QUERY_LIST)(HIMAGELIST, REFIID, void **);

typedef struct {
    CREATE_LIST Create;
    REPLACE_ICON ReplaceIcon;
    SET_OVERLAY SetOverlayImage;
    SET_COUNT SetImageCount;
    QUERY_LIST QueryInterface;
} COMCTL;

static SRWLOCK g_lock = SRWLOCK_INIT;
static COMCTL g_comctl;
static BOOL g_comctl_tried;
static ENTRY *g_entries;
static int g_count, g_capacity;
static HIMAGELIST g_lists[LIST_COUNT];
static int g_sizes[LIST_COUNT];

static BOOL load_comctl(void)
{
    if (g_comctl.Create)
        return TRUE;
    if (g_comctl_tried)
        return FALSE;
    g_comctl_tried = TRUE;
    HMODULE module = LoadLibraryW(L"comctl32.dll");
    if (!module)
        return FALSE;
    COMCTL c;
    c.ReplaceIcon = (REPLACE_ICON)(void *)GetProcAddress(module, "ImageList_ReplaceIcon");
    c.SetOverlayImage = (SET_OVERLAY)(void *)GetProcAddress(module, "ImageList_SetOverlayImage");
    c.SetImageCount = (SET_COUNT)(void *)GetProcAddress(module, "ImageList_SetImageCount");
    c.QueryInterface = (QUERY_LIST)(void *)GetProcAddress(module, "HIMAGELIST_QueryInterface");
    c.Create = (CREATE_LIST)(void *)GetProcAddress(module, "ImageList_Create");
    if (!c.ReplaceIcon || !c.SetOverlayImage || !c.SetImageCount || !c.QueryInterface || !c.Create)
        return FALSE;
    g_comctl = c;
    return TRUE;
}

static DWORD hash_text(const WCHAR *text)
{
    DWORD h = 2166136261u;
    for (; *text; text++)
        h = (h ^ (DWORD)*text) * 16777619u;
    return h;
}

static int list_size(int which)
{
    int size;
    switch (which) {
    case SHIL_LARGE:
        size = GetSystemMetrics(SM_CXICON);
        return size > 0 ? size : 32;
    case SHIL_SMALL:
        return 16;
    case SHIL_EXTRALARGE:
        return 48;
    case SHIL_SYSSMALL:
        size = GetSystemMetrics(SM_CXSMICON);
        return size > 0 ? size : 16;
    default:
        return 256;
    }
}

/* leaves a blank image when the icon cannot be made, so indexes stay aligned. */
static void append_image(int which, int index)
{
    HICON icon = ShLoadIconSource(&g_entries[index].Source, g_sizes[which], g_sizes[which]);
    int placed = icon ? g_comctl.ReplaceIcon(g_lists[which], -1, icon) : -1;
    if (icon)
        DestroyIcon(icon);
    if (placed < 0)
        g_comctl.SetImageCount(g_lists[which], (UINT)index + 1);
}

static BOOL grow_entries(void)
{
    if (g_count < g_capacity)
        return TRUE;
    int capacity = g_capacity ? g_capacity * 2 : 64;
    ENTRY *entries = ShAlloc((SIZE_T)capacity * sizeof(ENTRY));
    if (!entries)
        return FALSE;
    if (g_entries) {
        memcpy(entries, g_entries, (SIZE_T)g_count * sizeof(ENTRY));
        ShFree(g_entries);
    }
    g_entries = entries;
    g_capacity = capacity;
    return TRUE;
}

static int append_entry(const SH_ICON_SOURCE *source, DWORD hash)
{
    if (!grow_entries())
        return -1;
    int index = g_count++;
    g_entries[index].Source = *source;
    g_entries[index].Hash = hash;
    for (int which = 0; which < LIST_COUNT; which++)
        if (g_lists[which])
            append_image(which, index);
    return index;
}

/* the fixed entries are never looked up by name. */
static BOOL start_table(void)
{
    if (g_count)
        return TRUE;
    for (int i = 0; i < FIXED_ENTRIES; i++) {
        SH_ICON_SOURCE source;
        ShIconSourceStock(i == OVERLAY_ENTRY ? SIID_LINK : i, &source);
        WCHAR key[32];
        ShIconSourceKey(&source, key, RTL_NUMBER_OF(key));
        if (append_entry(&source, hash_text(key)) < 0)
            return FALSE;
    }
    return TRUE;
}

static HIMAGELIST list_locked(int which)
{
    if (g_lists[which])
        return g_lists[which];
    if (!load_comctl() || !start_table())
        return nullptr;
    int size = list_size(which);
    HIMAGELIST list = g_comctl.Create(size, size, ILC_COLOR32 | ILC_MASK, g_count + 16, 16);
    if (!list)
        return nullptr;
    /* keep a reference so a program that destroys a list it was given does not free it. */
    void *extra;
    g_comctl.QueryInterface(list, &IID_IImageList2, &extra);
    g_lists[which] = list;
    g_sizes[which] = size;
    for (int i = 0; i < g_count; i++)
        append_image(which, i);
    g_comctl.SetOverlayImage(list, OVERLAY_ENTRY, 1);
    return list;
}

HIMAGELIST ShSystemList(int which)
{
    if (which < 0 || which >= LIST_COUNT)
        return nullptr;
    AcquireSRWLockExclusive(&g_lock);
    HIMAGELIST list = list_locked(which);
    ReleaseSRWLockExclusive(&g_lock);
    return list;
}

/* adds the entry when missing, and makes the large or small list so the index can be drawn. */
int ShSystemIconIndex(const SH_ICON_SOURCE *source, UINT small)
{
    WCHAR key[MAX_PATH + 32];
    ShIconSourceKey(source, key, RTL_NUMBER_OF(key));
    DWORD hash = hash_text(key);
    AcquireSRWLockExclusive(&g_lock);
    int index = -1;
    if (list_locked(small ? SHIL_SYSSMALL : SHIL_LARGE) && g_count) {
        for (int i = 0; i < g_count && index < 0; i++) {
            if (g_entries[i].Hash != hash)
                continue;
            WCHAR other[MAX_PATH + 32];
            ShIconSourceKey(&g_entries[i].Source, other, RTL_NUMBER_OF(other));
            if (!wcscmp(key, other))
                index = i;
        }
        if (index < 0 && g_count < MAX_ENTRIES)
            index = append_entry(source, hash);
        if (index < 0)
            index = SIID_DOCNOASSOC;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return index;
}

SHSTDAPI HRESULT WINAPI SHGetImageList(int which, REFIID riid, void **object)
{
    if (!object)
        return E_INVALIDARG;
    *object = nullptr;
    if (!riid)
        return E_INVALIDARG;
    if (which < 0 || which >= LIST_COUNT)
        return E_INVALIDARG;
    HIMAGELIST list = ShSystemList(which);
    if (!list)
        return HRESULT_FROM_WIN32(ERROR_INVALID_FUNCTION);
    return g_comctl.QueryInterface(list, riid, object);
}

SHSTDAPI BOOL WINAPI Shell_GetImageLists(struct _IMAGELIST **large, struct _IMAGELIST **small)
{
    HIMAGELIST big = ShSystemList(SHIL_LARGE), little = ShSystemList(SHIL_SMALL);
    if (large)
        *large = big;
    if (small)
        *small = little;
    return big && little;
}

SHSTDAPI BOOL WINAPI FileIconInit(BOOL restore)
{
  HIMAGELIST large = ShSystemList(SHIL_LARGE);
  HIMAGELIST small = ShSystemList(SHIL_SMALL);
  return large != nullptr && small != nullptr;
}

SHSTDAPI int WINAPI Shell_GetCachedImageIndexW(
  LPCWSTR icon_path, int icon_index, UINT flags)
{
  if (!icon_path || !icon_path[0]) {
    return -1;
  }

  SH_ICON_SOURCE src;
  memset(&src, 0, sizeof(src));
  src.Stock = -1;
  src.Index = icon_index;
  src.Fallback = SIID_DOCNOASSOC;
  lstrcpynW(src.Path, icon_path, MAX_PATH);
  return ShSystemIconIndex(&src, 0);
}

SHSTDAPI int WINAPI Shell_GetCachedImageIndexA(
  LPCSTR icon_path, int icon_index, UINT flags)
{
  if (!icon_path || !icon_path[0]) {
    return -1;
  }

  WCHAR wide[MAX_PATH];
  if (!MultiByteToWideChar(CP_ACP, 0, icon_path, -1, wide, MAX_PATH)) {
    return -1;
  }
  return Shell_GetCachedImageIndexW(wide, icon_index, flags);
}

SHSTDAPI int WINAPI Shell_GetCachedImageIndex(
  LPCWSTR icon_path, int icon_index, UINT flags)
{
  return Shell_GetCachedImageIndexW(icon_path, icon_index, flags);
}

SHSTDAPI int WINAPI SHMapPIDLToSystemImageListIndex(
  IShellFolder *folder, PCUITEMID_CHILD pidl, int *index_sel)
{
  SH_ICON_SOURCE src;
  SH_ICON_SOURCE open_src;
  ShIconSourceStock(SIID_DOCNOASSOC, &src);
  ShIconSourceStock(SIID_DOCNOASSOC, &open_src);

  if (folder && pidl) {
    IExtractIconW *ext = nullptr;
    PCUITEMID_CHILD arr[1] = {pidl};
    if (SUCCEEDED(folder->lpVtbl->GetUIObjectOf(
          folder, nullptr, 1, arr, &IID_IExtractIconW, nullptr,
          (void **)&ext)) &&
        ext) {
      WCHAR path[MAX_PATH];
      int idx = 0;
      UINT flags = 0;
      if (SUCCEEDED(ext->lpVtbl->GetIconLocation(
            ext, 0, path, MAX_PATH, &idx, &flags)) &&
          path[0]) {
        memset(&src, 0, sizeof(src));
        src.Stock = -1;
        src.Index = idx;
        src.Fallback = SIID_DOCNOASSOC;
        lstrcpynW(src.Path, path, MAX_PATH);
      }
      if (index_sel &&
          SUCCEEDED(ext->lpVtbl->GetIconLocation(
            ext, GIL_OPENICON, path, MAX_PATH, &idx, &flags)) &&
          path[0]) {
        memset(&open_src, 0, sizeof(open_src));
        open_src.Stock = -1;
        open_src.Index = idx;
        open_src.Fallback = SIID_DOCNOASSOC;
        lstrcpynW(open_src.Path, path, MAX_PATH);
      }
      else {
        open_src = src;
      }
      ext->lpVtbl->Release(ext);
    }
    else {
      LPWSTR name = nullptr;
      if (SUCCEEDED(ShDisplayText(folder, pidl, SHGDN_FORPARSING, &name)) &&
          name) {
        DWORD attr = GetFileAttributesW(name);
        BOOL disk = (attr != INVALID_FILE_ATTRIBUTES);
        ShIconSourceForPath(name, disk ? attr : 0, disk, FALSE, &src);
        ShIconSourceForPath(name, disk ? attr : 0, disk, TRUE, &open_src);
        CoTaskMemFree(name);
      }
    }
  }

  int normal = ShSystemIconIndex(&src, 0);
  if (index_sel) {
    *index_sel = ShSystemIconIndex(&open_src, 0);
  }
  return normal;
}

SHSTDAPI void WINAPI SHUpdateImageW(
  LPCWSTR hash_item, int index, UINT flags, int image_index)
{
  if (!hash_item) {
    return;
  }

  int idx = image_index;
  if (idx < 0) {
    idx = Shell_GetCachedImageIndexW(hash_item, index, flags);
  }
  if (idx >= 0) {
    DWORD val = (DWORD)idx;
    SHChangeNotify(SHCNE_UPDATEIMAGE, SHCNF_DWORD, &val, nullptr);
  }
}

SHSTDAPI void WINAPI SHUpdateImageA(
  LPCSTR hash_item, int index, UINT flags, int image_index)
{
  if (!hash_item) {
    return;
  }

  WCHAR wide[MAX_PATH];
  if (MultiByteToWideChar(CP_ACP, 0, hash_item, -1, wide, MAX_PATH) > 0) {
    SHUpdateImageW(wide, index, flags, image_index);
  }
}

SHSTDAPI int WINAPI SHHandleUpdateImage(PCIDLIST_ABSOLUTE pidl_extra)
{
  if (!pidl_extra) {
    return -1;
  }

  const BYTE *raw = (const BYTE *)pidl_extra;
  USHORT cb = *(const USHORT *)raw;
  if (cb >= 6) {
    return *(const int *)(raw + 2);
  }
  return -1;
}

SHSTDAPI int WINAPI SHELL32_LookupBackIconIndex(
  LPCWSTR path, int index, UINT flags)
{
  return Shell_GetCachedImageIndexW(path, index, flags);
}

SHSTDAPI int WINAPI SHELL32_LookupFrontIconIndex(
  LPCWSTR path, int index, UINT flags)
{
  return Shell_GetCachedImageIndexW(path, index, flags);
}

SHSTDAPI int WINAPI SHELL32_AddToBackIconTable(LPCWSTR path, int index)
{
  return Shell_GetCachedImageIndexW(path, index, 0);
}

SHSTDAPI int WINAPI SHELL32_AddToFrontIconTable(
  LPCWSTR path, int index, UINT flags, int back_idx)
{
  return Shell_GetCachedImageIndexW(path, index, flags);
}

SHSTDAPI void WINAPI SHELL32_PurgeSystemIcon(int index)
{
  if (index >= 0) {
    DWORD val = (DWORD)index;
    SHChangeNotify(SHCNE_UPDATEIMAGE, SHCNF_DWORD, &val, nullptr);
  }
}

SHSTDAPI HRESULT WINAPI SHELL32_RefreshOverlayImages(void)
{
  SHChangeNotify(SHCNE_UPDATEIMAGE, SHCNF_DWORD, nullptr, nullptr);
  return S_OK;
}

SHSTDAPI int WINAPI SHELL32_SHAddSparseIcon(
  LPCWSTR path, int index, UINT flags)
{
  return Shell_GetCachedImageIndexW(path, index, flags);
}

SHSTDAPI BOOL WINAPI SHELL32_IconCacheCreate(void)
{
  return FileIconInit(FALSE);
}

SHSTDAPI void WINAPI SHELL32_IconCacheDestroy(HANDLE unused)
{
  AcquireSRWLockExclusive(&g_lock);
  g_count = 0;
  ReleaseSRWLockExclusive(&g_lock);
}

SHSTDAPI void WINAPI SHELL32_IconCacheHandleAssociationChanged(void)
{
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

SHSTDAPI BOOL WINAPI SHELL32_IconCacheRestore(BOOL restore)
{
  return FileIconInit(restore);
}
