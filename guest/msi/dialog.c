#include "msi_private.h"
#include <mime/win32/wingdi.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/richedit.h>
#include <mime/win32/olectl.h>

#define DIALOG_CLASS L"MsiDialogCloseClass"
#define BCM_SETSHIELD 0x160C

WINUSERAPI HICON WINAPI CreateIconFromResourceEx(PBYTE bits, DWORD size, BOOL icon, DWORD version, int cx, int cy,
                                                 UINT flags);
extern HMODULE MimeMsiModule;

/* the attributes of the Dialog and Control tables. */
enum { DIALOG_VISIBLE = 1, DIALOG_MODAL = 2, DIALOG_MINIMIZE = 4, DIALOG_ERROR = 0x10000 };
enum {
    CONTROL_VISIBLE = 1, CONTROL_ENABLED = 2, CONTROL_SUNKEN = 4, CONTROL_INDIRECT = 8, CONTROL_RIGHT = 0x40,
    TEXT_TRANSPARENT = 0x10000, TEXT_NOPREFIX = 0x20000, TEXT_NOWRAP = 0x40000,
    BUTTON_BITMAP = 0x40000, BUTTON_ICON = 0x80000, IMAGE_FIXED = 0x100000, ICON_SIZE = 0x600000,
    BUTTON_SHIELD = 0x800000, PROGRESS_BLOCKS = 0x10000, RADIO_BORDER = 0x1000000,
};

enum {
    KIND_TEXT, KIND_BUTTON, KIND_LINE, KIND_BITMAP, KIND_ICON, KIND_PROGRESS, KIND_SCROLLABLE, KIND_CHECK, KIND_RADIO,
    KIND_EDIT, KIND_PATH, KIND_COMBO, KIND_LIST, KIND_GROUP, KIND_DIRECTORY_COMBO, KIND_DIRECTORY_LIST, KIND_VOLUMES,
    KIND_OTHER
};

enum { RESULT_NONE, RESULT_RETURN, RESULT_EXIT, RESULT_RETRY, RESULT_IGNORE, RESULT_ERROR };

typedef struct STYLE {
    struct STYLE *Next;
    PWSTR Name;
    HFONT Font;
    COLORREF Color;
    BOOL Colored;
} STYLE;

typedef struct OPTION {
    PWSTR Value;
    HWND Window;
    UINT Id;
} OPTION;

typedef struct CONTROL {
    struct CONTROL *Next;
    struct DIALOG *Dialog;
    PWSTR Name, Property, Text, Follower, Shown;
    ULONG Kind;
    int X, Y, Width, Height;
    DWORD Attributes;
    UINT Id;
    HWND Window;
    STYLE *Style;
    HBITMAP Bitmap;
    HICON Icon;
    OPTION *Options;
    ULONG OptionCount;
    BOOL Chained;
} CONTROL;

typedef struct MAPPING {
    struct MAPPING *Next;
    PWSTR Control, Event, Attribute;
} MAPPING;

typedef struct DIALOG {
    struct DIALOG *Parent;
    MSIHANDLE Handle;
    MIME_MSI_PACKAGE *Package;
    PWSTR Name, Title, First, Default, Cancel, Following;
    int Horizontal, Vertical, Width, Height, Unit;
    DWORD Attributes;
    HWND Window;
    CONTROL *Controls;
    STYLE *Styles;
    MAPPING *Mappings;
    MIME_MSI_PROPERTY *Saved;
    HFONT Font;
    UINT NextId, DefaultId, Result, ErrorResult;
    BOOL Finished, Updating;
    LONGLONG Total, Done;
    int Step, Position;
    BOOL Backward, StepOnData;
} DIALOG;

typedef struct EVENT {
    PWSTR Event, Argument, Condition;
    int Order;
} EVENT;

static BOOL session_active, cancel_requested, class_registered;
static UINT session_level;
static HWND session_owner;
static DIALOG *modeless;
static WNDPROC static_procedure;

static void lock(void)
{
    AcquireSRWLockExclusive(&MimeMsiLock);
}

static void unlock(void)
{
    ReleaseSRWLockExclusive(&MimeMsiLock);
}

static PWSTR get_property(DIALOG *dialog, PCWSTR name)
{
    lock();
    PWSTR value = MimeMsiDuplicate(MimeMsiGetProperty(dialog->Package, name));
    unlock();
    return value;
}

static void set_property(DIALOG *dialog, PCWSTR name, PCWSTR value)
{
    lock();
    MimeMsiSetProperty(dialog->Package, name, value ? value : L"");
    unlock();
}

static PWSTR format_text(DIALOG *dialog, PCWSTR template)
{
    PWSTR text = nullptr;
    lock();
    if (MimeMsiFormat(dialog->Package, template ? template : L"", &text))
        text = nullptr;
    unlock();
    return text ? text : MimeMsiDuplicate(L"");
}

static BOOL condition_true(DIALOG *dialog, PCWSTR condition)
{
    lock();
    MSICONDITION result = MimeMsiEvaluateCondition(dialog->Package, condition ? condition : L"");
    unlock();
    return result == MSICONDITION_TRUE;
}

static int to_integer(PCWSTR text)
{
    int value = 0;
    BOOL negative = *text == L'-';
    for (text += negative; *text >= L'0' && *text <= L'9'; text++)
        value = value * 10 + (*text - L'0');
    return negative ? -value : value;
}

static int scale(const DIALOG *dialog, int units)
{
    return MulDiv(units, dialog->Unit, 12);
}

static PCWSTR cell_text(MIME_MSI_DATABASE *database, MIME_MSI_TABLE *table, ULONG row, PCWSTR column)
{
    PCWSTR text = MimeMsiText(database, table, row, MimeMsiColumn(table, column, TRUE));
    return text ? text : L"";
}

static int cell_integer(MIME_MSI_TABLE *table, ULONG row, PCWSTR column)
{
    ULONG index = MimeMsiColumn(table, column, FALSE);
    int value = index == UINT32_MAX ? MSI_NULL_INTEGER : MimeMsiInteger(table, row, index);
    return value == MSI_NULL_INTEGER ? 0 : value;
}

/* the property a control edits, which an indirect control finds named in the value of its own. */
static PWSTR bound_property(CONTROL *control)
{
    if (!control->Property || !*control->Property)
        return nullptr;
    if (control->Attributes & CONTROL_INDIRECT)
        return get_property(control->Dialog, control->Property);
    return MimeMsiDuplicate(control->Property);
}

static PWSTR bound_value(CONTROL *control)
{
    PWSTR name = bound_property(control);
    PWSTR value = name && *name ? get_property(control->Dialog, name) : MimeMsiDuplicate(L"");
    MimeMsiFree(name);
    return value;
}

static void set_bound_value(CONTROL *control, PCWSTR value)
{
    PWSTR name = bound_property(control);
    if (name && *name)
        set_property(control->Dialog, name, value);
    MimeMsiFree(name);
}

static CONTROL *find_control(DIALOG *dialog, PCWSTR name)
{
    for (CONTROL *control = dialog->Controls; control && name; control = control->Next)
        if (!wcscmp(control->Name, name))
            return control;
    return nullptr;
}

static STYLE *find_style(DIALOG *dialog, PCWSTR name, SIZE_T length)
{
    for (STYLE *style = dialog->Styles; style; style = style->Next)
        if (wcslen(style->Name) == length && !wcsncmp(style->Name, name, length))
            return style;
    lock();
    MIME_MSI_DATABASE *database = dialog->Package->Database;
    MIME_MSI_TABLE *table;
    STYLE *style = nullptr;
    if (!MimeMsiLoadTable(database, L"TextStyle", &table)) {
        for (ULONG row = 0; row < table->Rows && !style; row++) {
            PCWSTR key = cell_text(database, table, row, L"TextStyle");
            if (wcslen(key) != length || wcsncmp(key, name, length))
                continue;
            style = MimeMsiAllocate(sizeof(*style));
            if (!style)
                break;
            style->Name = MimeMsiDuplicate(key);
            LOGFONTW font = {};
            HDC screen = GetDC(nullptr);
            font.lfHeight = -MulDiv(cell_integer(table, row, L"Size"), GetDeviceCaps(screen, LOGPIXELSY), 72);
            ReleaseDC(nullptr, screen);
            int bits = cell_integer(table, row, L"StyleBits");
            font.lfWeight = bits & 1 ? FW_BOLD : FW_NORMAL;
            font.lfItalic = (bits & 2) != 0;
            font.lfUnderline = (bits & 4) != 0;
            font.lfStrikeOut = (bits & 8) != 0;
            font.lfCharSet = DEFAULT_CHARSET;
            lstrcpynW(font.lfFaceName, cell_text(database, table, row, L"FaceName"), LF_FACESIZE);
            style->Font = CreateFontIndirectW(&font);
            ULONG color = MimeMsiColumn(table, L"Color", FALSE);
            int value = color == UINT32_MAX ? MSI_NULL_INTEGER : MimeMsiInteger(table, row, color);
            style->Colored = value != MSI_NULL_INTEGER;
            style->Color = style->Colored ? (COLORREF)value & 0xffffff : 0;
            style->Next = dialog->Styles;
            dialog->Styles = style;
        }
    }
    unlock();
    return style;
}

/* a text starts with the style it is drawn in, {\name} or {&name}. */
static PCWSTR strip_style(DIALOG *dialog, PCWSTR text, STYLE **style)
{
    while (text[0] == L'{' && (text[1] == L'\\' || text[1] == L'&')) {
        PCWSTR end = wcschr(text, L'}');
        if (!end)
            break;
        STYLE *found = find_style(dialog, text + 2, (SIZE_T)(end - text - 2));
        if (found && style)
            *style = found;
        text = end + 1;
    }
    return text;
}

static HFONT control_font(CONTROL *control)
{
    return control->Style && control->Style->Font ? control->Style->Font : control->Dialog->Font;
}

static BYTE *read_binary(DIALOG *dialog, PCWSTR name, SIZE_T *size)
{
    WCHAR stream[256];
    BYTE *data = nullptr;
    _snwprintf(stream, RTL_NUMBER_OF(stream), L"Binary.%s", name);
    stream[RTL_NUMBER_OF(stream) - 1] = 0;
    lock();
    if (MimeMsiReadBinary(dialog->Package->Database, stream, &data, size))
        data = nullptr;
    unlock();
    return data;
}

/* the picture of a Binary row at the size of its control, or at its own size when the control does not stretch it. */
static HBITMAP load_bitmap(DIALOG *dialog, PCWSTR name, int width, int height, BOOL fixed)
{
    SIZE_T size;
    BYTE *data = read_binary(dialog, name, &size);
    if (!data)
        return nullptr;
    HBITMAP result = nullptr;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    void *bytes = memory ? GlobalLock(memory) : nullptr;
    IStream *stream = nullptr;
    IPicture *picture = nullptr;
    if (bytes) {
        memcpy(bytes, data, size);
        GlobalUnlock(memory);
    }
    MimeMsiFree(data);
    if (!bytes || FAILED(CreateStreamOnHGlobal(memory, TRUE, &stream))) {
        if (memory)
            GlobalFree(memory);
        return nullptr;
    }
    SHORT type = 0;
    OLE_HANDLE handle = 0;
    BITMAP info;
    if (SUCCEEDED(OleLoadPicture(stream, (LONG)size, FALSE, &IID_IPicture, (void **)&picture)) &&
        SUCCEEDED(picture->lpVtbl->get_Type(picture, &type)) && type == PICTYPE_BITMAP &&
        SUCCEEDED(picture->lpVtbl->get_Handle(picture, &handle)) &&
        GetObjectW((HBITMAP)(UINT_PTR)handle, sizeof(info), &info)) {
        if (fixed) {
            width = info.bmWidth;
            height = info.bmHeight;
        }
        HDC screen = GetDC(nullptr);
        HDC from = CreateCompatibleDC(screen), to = CreateCompatibleDC(screen);
        result = CreateCompatibleBitmap(screen, width, height);
        if (from && to && result) {
            HGDIOBJ old_from = SelectObject(from, (HBITMAP)(UINT_PTR)handle), old_to = SelectObject(to, result);
            SetStretchBltMode(to, HALFTONE);
            SetBrushOrgEx(to, 0, 0, nullptr);
            StretchBlt(to, 0, 0, width, height, from, 0, 0, info.bmWidth, info.bmHeight, SRCCOPY);
            SelectObject(from, old_from);
            SelectObject(to, old_to);
        }
        DeleteDC(from);
        DeleteDC(to);
        ReleaseDC(nullptr, screen);
    }
    if (picture)
        picture->lpVtbl->Release(picture);
    stream->lpVtbl->Release(stream);
    return result;
}

/* the image of an icon file that is nearest the wanted size. */
static HICON load_icon(DIALOG *dialog, PCWSTR name, int wanted)
{
    SIZE_T size;
    BYTE *data = read_binary(dialog, name, &size);
    HICON icon = nullptr;
    if (data && size >= 6 && data[2] == 1 && !data[3]) {
        ULONG count = data[4] | data[5] << 8, best = UINT32_MAX;
        int distance = INT32_MAX;
        for (ULONG i = 0; i < count && 6 + (i + 1) * 16 <= size; i++) {
            int width = data[6 + i * 16] ? data[6 + i * 16] : 256;
            int delta = width > wanted ? width - wanted : wanted - width;
            if (delta <= distance) {
                distance = delta;
                best = i;
            }
        }
        if (best != UINT32_MAX) {
            const BYTE *entry = data + 6 + best * 16;
            DWORD bytes = entry[8] | entry[9] << 8 | entry[10] << 16 | (DWORD)entry[11] << 24;
            DWORD offset = entry[12] | entry[13] << 8 | entry[14] << 16 | (DWORD)entry[15] << 24;
            if (offset <= size && bytes <= size - offset)
                icon = CreateIconFromResourceEx(data + offset, bytes, TRUE, 0x00030000, wanted, wanted, 0);
        }
    }
    MimeMsiFree(data);
    return icon;
}

static int icon_size(DWORD attributes)
{
    switch (attributes & ICON_SIZE) {
    case 0x200000: return 16;
    case 0x400000: return 32;
    case 0x600000: return 48;
    }
    return GetSystemMetrics(SM_CXICON);
}

static void free_control(CONTROL *control)
{
    for (ULONG i = 0; i < control->OptionCount; i++)
        MimeMsiFree(control->Options[i].Value);
    MimeMsiFree(control->Options);
    if (control->Bitmap)
        DeleteObject(control->Bitmap);
    if (control->Icon)
        DestroyIcon(control->Icon);
    MimeMsiFree(control->Name);
    MimeMsiFree(control->Property);
    MimeMsiFree(control->Text);
    MimeMsiFree(control->Follower);
    MimeMsiFree(control->Shown);
    MimeMsiFree(control);
}

static void free_properties(MIME_MSI_PROPERTY *list)
{
    while (list) {
        MIME_MSI_PROPERTY *next = list->Next;
        MimeMsiFree(list->Name);
        MimeMsiFree(list->Value);
        MimeMsiFree(list);
        list = next;
    }
}

static void destroy_dialog(DIALOG *dialog)
{
    if (dialog->Window) {
        SetWindowLongPtrW(dialog->Window, GWLP_USERDATA, 0);
        DestroyWindow(dialog->Window);
    }
    while (dialog->Controls) {
        CONTROL *next = dialog->Controls->Next;
        free_control(dialog->Controls);
        dialog->Controls = next;
    }
    while (dialog->Styles) {
        STYLE *next = dialog->Styles->Next;
        if (dialog->Styles->Font)
            DeleteObject(dialog->Styles->Font);
        MimeMsiFree(dialog->Styles->Name);
        MimeMsiFree(dialog->Styles);
        dialog->Styles = next;
    }
    while (dialog->Mappings) {
        MAPPING *next = dialog->Mappings->Next;
        MimeMsiFree(dialog->Mappings->Control);
        MimeMsiFree(dialog->Mappings->Event);
        MimeMsiFree(dialog->Mappings->Attribute);
        MimeMsiFree(dialog->Mappings);
        dialog->Mappings = next;
    }
    free_properties(dialog->Saved);
    MimeMsiFree(dialog->Name);
    MimeMsiFree(dialog->Title);
    MimeMsiFree(dialog->First);
    MimeMsiFree(dialog->Default);
    MimeMsiFree(dialog->Cancel);
    MimeMsiFree(dialog->Following);
    lock();
    MimeMsiRelease(&dialog->Package->Object);
    unlock();
    MimeMsiFree(dialog);
}

static ULONG control_kind(PCWSTR type)
{
    static const struct {
        PCWSTR Name;
        ULONG Kind;
    } KINDS[] = {
        {L"Text", KIND_TEXT}, {L"PushButton", KIND_BUTTON}, {L"Line", KIND_LINE}, {L"Bitmap", KIND_BITMAP},
        {L"Icon", KIND_ICON}, {L"ProgressBar", KIND_PROGRESS}, {L"ScrollableText", KIND_SCROLLABLE},
        {L"CheckBox", KIND_CHECK}, {L"RadioButtonGroup", KIND_RADIO}, {L"Edit", KIND_EDIT}, {L"MaskedEdit", KIND_EDIT},
        {L"PathEdit", KIND_PATH}, {L"ComboBox", KIND_COMBO}, {L"ListBox", KIND_LIST}, {L"GroupBox", KIND_GROUP},
        {L"DirectoryCombo", KIND_DIRECTORY_COMBO}, {L"DirectoryList", KIND_DIRECTORY_LIST},
        {L"VolumeCostList", KIND_VOLUMES},
    };
    for (ULONG i = 0; i < RTL_NUMBER_OF(KINDS); i++)
        if (!wcscmp(type, KINDS[i].Name))
            return KINDS[i].Kind;
    return KIND_OTHER;
}

/* reads the rows of a dialog, with the lock held. */
static DIALOG *load_dialog(MSIHANDLE handle, MIME_MSI_PACKAGE *package, PCWSTR name)
{
    MIME_MSI_DATABASE *database = package->Database;
    MIME_MSI_TABLE *table;
    if (MimeMsiLoadTable(database, L"Dialog", &table))
        return nullptr;
    ULONG row = 0;
    while (row < table->Rows && wcscmp(cell_text(database, table, row, L"Dialog"), name))
        row++;
    if (row == table->Rows)
        return nullptr;
    DIALOG *dialog = MimeMsiAllocate(sizeof(*dialog));
    if (!dialog)
        return nullptr;
    dialog->Handle = handle;
    dialog->Package = package;
    package->Object.References++;
    dialog->Name = MimeMsiDuplicate(name);
    dialog->Title = MimeMsiDuplicate(cell_text(database, table, row, L"Title"));
    dialog->First = MimeMsiDuplicate(cell_text(database, table, row, L"Control_First"));
    dialog->Default = MimeMsiDuplicate(cell_text(database, table, row, L"Control_Default"));
    dialog->Cancel = MimeMsiDuplicate(cell_text(database, table, row, L"Control_Cancel"));
    dialog->Horizontal = cell_integer(table, row, L"HCentering");
    dialog->Vertical = cell_integer(table, row, L"VCentering");
    dialog->Width = cell_integer(table, row, L"Width");
    dialog->Height = cell_integer(table, row, L"Height");
    dialog->Attributes = (DWORD)cell_integer(table, row, L"Attributes");
    dialog->NextId = 100;
    CONTROL **tail = &dialog->Controls;
    if (!MimeMsiLoadTable(database, L"Control", &table)) {
        for (row = 0; row < table->Rows; row++) {
            if (wcscmp(cell_text(database, table, row, L"Dialog_"), name))
                continue;
            CONTROL *control = MimeMsiAllocate(sizeof(*control));
            if (!control)
                break;
            control->Dialog = dialog;
            control->Name = MimeMsiDuplicate(cell_text(database, table, row, L"Control"));
            control->Kind = control_kind(cell_text(database, table, row, L"Type"));
            control->X = cell_integer(table, row, L"X");
            control->Y = cell_integer(table, row, L"Y");
            control->Width = cell_integer(table, row, L"Width");
            control->Height = cell_integer(table, row, L"Height");
            control->Attributes = (DWORD)cell_integer(table, row, L"Attributes");
            control->Property = MimeMsiDuplicate(cell_text(database, table, row, L"Property"));
            control->Text = MimeMsiDuplicate(cell_text(database, table, row, L"Text"));
            control->Follower = MimeMsiDuplicate(cell_text(database, table, row, L"Control_Next"));
            *tail = control;
            tail = &control->Next;
        }
    }
    if (!MimeMsiLoadTable(database, L"EventMapping", &table)) {
        for (row = 0; row < table->Rows; row++) {
            if (wcscmp(cell_text(database, table, row, L"Dialog_"), name))
                continue;
            MAPPING *mapping = MimeMsiAllocate(sizeof(*mapping));
            if (!mapping)
                break;
            mapping->Control = MimeMsiDuplicate(cell_text(database, table, row, L"Control_"));
            mapping->Event = MimeMsiDuplicate(cell_text(database, table, row, L"Event"));
            mapping->Attribute = MimeMsiDuplicate(cell_text(database, table, row, L"Attribute"));
            mapping->Next = dialog->Mappings;
            dialog->Mappings = mapping;
        }
    }
    return dialog;
}

/* the rows of a table of choices for a property: its values and labels in their order. */
static void load_options(CONTROL *control, PCWSTR table_name, PCWSTR property)
{
    lock();
    MIME_MSI_DATABASE *database = control->Dialog->Package->Database;
    MIME_MSI_TABLE *table;
    if (!MimeMsiLoadTable(database, table_name, &table)) {
        ULONG count = 0;
        for (ULONG row = 0; row < table->Rows; row++)
            count += !wcscmp(cell_text(database, table, row, L"Property"), property);
        control->Options = MimeMsiAllocate((count ? count : 1) * sizeof(OPTION));
        int last = INT32_MIN;
        while (control->Options && control->OptionCount < count) {
            ULONG best = UINT32_MAX;
            int best_order = INT32_MAX;
            for (ULONG row = 0; row < table->Rows; row++) {
                int order = cell_integer(table, row, L"Order");
                if (!wcscmp(cell_text(database, table, row, L"Property"), property) && order > last && order < best_order) {
                    best = row;
                    best_order = order;
                }
            }
            if (best == UINT32_MAX)
                break;
            last = best_order;
            OPTION *option = &control->Options[control->OptionCount++];
            option->Value = MimeMsiDuplicate(cell_text(database, table, best, L"Value"));
            option->Id = best;
        }
    }
    unlock();
}

static PWSTR option_text(CONTROL *control, PCWSTR table_name, ULONG row, PCWSTR column)
{
    lock();
    MIME_MSI_DATABASE *database = control->Dialog->Package->Database;
    MIME_MSI_TABLE *table;
    PWSTR text = nullptr;
    if (!MimeMsiLoadTable(database, table_name, &table) && row < table->Rows)
        text = MimeMsiDuplicate(cell_text(database, table, row, column));
    unlock();
    return text ? text : MimeMsiDuplicate(L"");
}

static int option_integer(CONTROL *control, PCWSTR table_name, ULONG row, PCWSTR column)
{
    lock();
    MIME_MSI_TABLE *table;
    int value = 0;
    if (!MimeMsiLoadTable(control->Dialog->Package->Database, table_name, &table) && row < table->Rows)
        value = cell_integer(table, row, column);
    unlock();
    return value;
}

static HWND child(CONTROL *control, PCWSTR class, PCWSTR text, DWORD style, DWORD extended, UINT id, int x, int y,
                  int width, int height)
{
    DIALOG *dialog = control->Dialog;
    if (control->Attributes & CONTROL_VISIBLE)
        style |= WS_VISIBLE;
    if (!(control->Attributes & CONTROL_ENABLED))
        style |= WS_DISABLED;
    HWND window = CreateWindowExW(extended, class, text, style | WS_CHILD, scale(dialog, x), scale(dialog, y),
                                  scale(dialog, width), scale(dialog, height), dialog->Window, (HMENU)(UINT_PTR)id,
                                  MimeMsiModule, nullptr);
    if (window)
        SendMessageW(window, WM_SETFONT, (WPARAM)control_font(control), FALSE);
    return window;
}

/* the part of the dialog under a text: its face and the pictures the text lies on. */
static void paint_under(CONTROL *text, HDC dc, const RECT *client)
{
    DIALOG *dialog = text->Dialog;
    FillRect(dc, client, GetSysColorBrush(COLOR_BTNFACE));
    if (!(text->Attributes & TEXT_TRANSPARENT))
        return;
    RECT own;
    GetWindowRect(text->Window, &own);
    for (CONTROL *control = dialog->Controls; control; control = control->Next) {
        RECT other;
        if (control->Kind != KIND_BITMAP || !control->Bitmap || !control->Window || !IsWindowVisible(control->Window))
            continue;
        GetWindowRect(control->Window, &other);
        BITMAP info;
        GetObjectW(control->Bitmap, sizeof(info), &info);
        int left = other.left + (other.right - other.left - info.bmWidth) / 2 - own.left;
        int top = other.top + (other.bottom - other.top - info.bmHeight) / 2 - own.top;
        HDC memory = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(memory, control->Bitmap);
        int saved = SaveDC(dc);
        IntersectClipRect(dc, other.left - own.left, other.top - own.top, other.right - own.left, other.bottom - own.top);
        BitBlt(dc, left, top, info.bmWidth, info.bmHeight, memory, 0, 0, SRCCOPY);
        RestoreDC(dc, saved);
        SelectObject(memory, old);
        DeleteDC(memory);
    }
}

static void paint_text(CONTROL *control, HDC dc)
{
    RECT client;
    GetClientRect(control->Window, &client);
    paint_under(control, dc, &client);
    HGDIOBJ old = SelectObject(dc, control_font(control));
    SetBkMode(dc, TRANSPARENT);
    COLORREF color = control->Style && control->Style->Colored ? control->Style->Color : GetSysColor(COLOR_BTNTEXT);
    SetTextColor(dc, IsWindowEnabled(control->Window) ? color : GetSysColor(COLOR_GRAYTEXT));
    UINT flags = DT_EXPANDTABS | (control->Attributes & CONTROL_RIGHT ? DT_RIGHT : DT_LEFT);
    if (!(control->Attributes & TEXT_NOWRAP))
        flags |= DT_WORDBREAK;
    if (control->Attributes & TEXT_NOPREFIX)
        flags |= DT_NOPREFIX;
    DrawTextW(dc, control->Shown ? control->Shown : L"", -1, &client, flags);
    SelectObject(dc, old);
}

/* a text is a static window of user32 that the installer draws itself, over the picture behind it. */
static LRESULT CALLBACK text_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    CONTROL *control = (CONTROL *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (control) {
        switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(window, &paint);
            paint_text(control, dc);
            EndPaint(window, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            paint_text(control, (HDC)wparam);
            return 0;
        case WM_SETTEXT:
        case WM_ENABLE: {
            LRESULT result = DefWindowProcW(window, message, wparam, lparam);
            InvalidateRect(window, nullptr, TRUE);
            return result;
        }
        case WM_NCDESTROY:
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        }
    }
    return CallWindowProcW(static_procedure, window, message, wparam, lparam);
}

static DWORD CALLBACK stream_in(DWORD_PTR cookie, LPBYTE buffer, LONG size, LONG *done)
{
    struct {
        const char *Text;
        SIZE_T Left;
    } *source = (void *)cookie;
    SIZE_T count = source->Left < (SIZE_T)size ? source->Left : (SIZE_T)size;
    memcpy(buffer, source->Text, count);
    source->Text += count;
    source->Left -= count;
    *done = (LONG)count;
    return 0;
}

static void set_rich_text(HWND window, PCWSTR text)
{
    int bytes = WideCharToMultiByte(CP_ACP, 0, text, -1, nullptr, 0, nullptr, nullptr);
    char *ansi = bytes ? MimeMsiAllocate(bytes) : nullptr;
    if (!ansi)
        return;
    WideCharToMultiByte(CP_ACP, 0, text, -1, ansi, bytes, nullptr, nullptr);
    struct {
        const char *Text;
        SIZE_T Left;
    } source = {ansi, (SIZE_T)bytes - 1};
    EDITSTREAM stream = {(DWORD_PTR)&source, 0, stream_in};
    SendMessageW(window, EM_STREAMIN, bytes > 5 && !memcmp(ansi, "{\\rtf", 5) ? SF_RTF : SF_TEXT, (LPARAM)&stream);
    MimeMsiFree(ansi);
}

static PWSTR with_backslash(PCWSTR path)
{
    SIZE_T length = wcslen(path);
    PWSTR result = MimeMsiAllocate((length + 2) * sizeof(WCHAR));
    if (!result)
        return nullptr;
    memcpy(result, path, length * sizeof(WCHAR));
    if (length && result[length - 1] != L'\\')
        result[length++] = L'\\';
    result[length] = 0;
    return result;
}

/* the folder above a path that ends with a backslash, nothing above a root. */
static PWSTR parent_path(PCWSTR path)
{
    PWSTR result = with_backslash(path);
    SIZE_T length = result ? wcslen(result) : 0;
    if (length <= 3) {
        MimeMsiFree(result);
        return nullptr;
    }
    result[length - 1] = 0;
    PWSTR separator = wcsrchr(result, L'\\');
    if (!separator) {
        MimeMsiFree(result);
        return nullptr;
    }
    separator[1] = 0;
    return result;
}

static void fill_directory_combo(CONTROL *control, PCWSTR path)
{
    HWND window = control->Window;
    SendMessageW(window, CB_RESETCONTENT, 0, 0);
    DWORD drives = GetLogicalDrives();
    WCHAR root[] = L"A:\\";
    for (ULONG i = 0; i < 26; i++) {
        if (!(drives & (1u << i)))
            continue;
        root[0] = (WCHAR)(L'A' + i);
        SendMessageW(window, CB_ADDSTRING, 0, (LPARAM)root);
        if (!path[0] || (path[0] | 0x20) != (root[0] | 0x20) || path[1] != L':')
            continue;
        /* the folders down to the one shown come under their drive. */
        PWSTR full = with_backslash(path);
        for (PWSTR cursor = full ? full + 3 : nullptr; cursor && *cursor; cursor++) {
            if (*cursor != L'\\')
                continue;
            WCHAR kept = cursor[1];
            cursor[1] = 0;
            SendMessageW(window, CB_ADDSTRING, 0, (LPARAM)full);
            cursor[1] = kept;
        }
        MimeMsiFree(full);
    }
    PWSTR full = with_backslash(path);
    if (full)
        SendMessageW(window, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)full);
    MimeMsiFree(full);
}

static void fill_directory_list(CONTROL *control, PCWSTR path)
{
    HWND window = control->Window;
    SendMessageW(window, LVM_DELETEALLITEMS, 0, 0);
    PWSTR pattern = MimeMsiAllocate((wcslen(path) + 3) * sizeof(WCHAR));
    if (!pattern)
        return;
    wcscpy(pattern, path);
    if (*pattern && pattern[wcslen(pattern) - 1] != L'\\')
        wcscat(pattern, L"\\");
    wcscat(pattern, L"*");
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    MimeMsiFree(pattern);
    if (search == INVALID_HANDLE_VALUE)
        return;
    int index = 0;
    do {
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (found.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) ||
            !wcscmp(found.cFileName, L".") || !wcscmp(found.cFileName, L".."))
            continue;
        LVITEMW item = {.mask = LVIF_TEXT, .iItem = index++, .pszText = found.cFileName};
        SendMessageW(window, LVM_INSERTITEMW, 0, (LPARAM)&item);
    } while (FindNextFileW(search, &found));
    FindClose(search);
}

static void format_size(ULONGLONG bytes, WCHAR text[32])
{
    if (bytes >= 1ull << 30)
        _snwprintf(text, 32, L"%uGB", (UINT)(bytes >> 30));
    else if (bytes >= 1ull << 20)
        _snwprintf(text, 32, L"%uMB", (UINT)(bytes >> 20));
    else
        _snwprintf(text, 32, L"%uKB", (UINT)(bytes >> 10));
}

static PWSTR interface_text(DIALOG *dialog, PCWSTR key, PCWSTR fallback)
{
    lock();
    MIME_MSI_DATABASE *database = dialog->Package->Database;
    MIME_MSI_TABLE *table;
    PWSTR text = nullptr;
    if (!MimeMsiLoadTable(database, L"UIText", &table))
        for (ULONG row = 0; row < table->Rows && !text; row++)
            if (!wcscmp(cell_text(database, table, row, L"Key"), key))
                text = MimeMsiDuplicate(cell_text(database, table, row, L"Text"));
    unlock();
    return text ? text : MimeMsiDuplicate(fallback);
}

/* the fixed drives with their size and their free space. the text of the control gives the widths of its columns. */
static void fill_volumes(CONTROL *control)
{
    static const PCWSTR KEYS[] = {L"VolumeCostVolume", L"VolumeCostSize", L"VolumeCostAvailable", L"VolumeCostRequired",
                                  L"VolumeCostDifference"};
    static const PCWSTR NAMES[] = {L"Volume", L"Disk Size", L"Available", L"Required", L"Difference"};
    DIALOG *dialog = control->Dialog;
    PCWSTR widths = control->Text ? control->Text : L"";
    for (int column = 0; column < 5; column++) {
        int width = 70;
        if (*widths == L'{') {
            width = to_integer(widths + 1);
            widths = wcschr(widths, L'}');
            widths = widths ? widths + 1 : L"";
        }
        PWSTR title = interface_text(dialog, KEYS[column], NAMES[column]);
        LVCOLUMNW header = {.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT, .fmt = column ? LVCFMT_RIGHT : LVCFMT_LEFT,
                            .cx = scale(dialog, width), .pszText = title};
        SendMessageW(control->Window, LVM_INSERTCOLUMNW, column, (LPARAM)&header);
        MimeMsiFree(title);
    }
    DWORD drives = GetLogicalDrives();
    WCHAR root[] = L"A:\\";
    int index = 0;
    for (ULONG i = 0; i < 26; i++) {
        root[0] = (WCHAR)(L'A' + i);
        ULARGE_INTEGER available, total;
        if (!(drives & (1u << i)) || GetDriveTypeW(root) != DRIVE_FIXED ||
            !GetDiskFreeSpaceExW(root, &available, &total, nullptr))
            continue;
        WCHAR name[] = {root[0], L':', 0}, text[32];
        LVITEMW item = {.mask = LVIF_TEXT, .iItem = index, .pszText = name};
        SendMessageW(control->Window, LVM_INSERTITEMW, 0, (LPARAM)&item);
        ULONGLONG values[] = {total.QuadPart, available.QuadPart, 0, available.QuadPart};
        for (int column = 0; column < 4; column++) {
            format_size(values[column], text);
            item.iSubItem = column + 1;
            item.pszText = text;
            SendMessageW(control->Window, LVM_SETITEMTEXTW, index, (LPARAM)&item);
        }
        index++;
    }
}

static void create_control(CONTROL *control)
{
    DIALOG *dialog = control->Dialog;
    PCWSTR raw = strip_style(dialog, control->Text ? control->Text : L"", &control->Style);
    DWORD edge = control->Attributes & CONTROL_SUNKEN ? WS_EX_CLIENTEDGE : 0;
    DWORD right = control->Attributes & CONTROL_RIGHT ? WS_EX_RIGHT : 0;
    UINT id = control->Id = dialog->NextId++;
    int x = control->X, y = control->Y, width = control->Width, height = control->Height;
    switch (control->Kind) {
    case KIND_TEXT:
        control->Shown = format_text(dialog, raw);
        control->Window = child(control, L"Static", control->Shown, SS_LEFT | (control->Attributes & TEXT_NOPREFIX ? SS_NOPREFIX : 0),
                                edge, id, x, y, width, height);
        if (control->Window) {
            SetWindowLongPtrW(control->Window, GWLP_USERDATA, (LONG_PTR)control);
            static_procedure = (WNDPROC)SetWindowLongPtrW(control->Window, GWLP_WNDPROC, (LONG_PTR)text_procedure);
        }
        break;
    case KIND_BUTTON: {
        DWORD style = BS_PUSHBUTTON | BS_MULTILINE;
        if (control->Attributes & BUTTON_ICON)
            style |= BS_ICON;
        else if (control->Attributes & BUTTON_BITMAP)
            style |= BS_BITMAP;
        BOOL image = (control->Attributes & (BUTTON_ICON | BUTTON_BITMAP)) != 0;
        if (!image)
            control->Shown = format_text(dialog, raw);
        control->Window = child(control, L"Button", image ? L"" : control->Shown, style, right, id, x, y, width, height);
        if (control->Attributes & BUTTON_ICON) {
            control->Icon = load_icon(dialog, raw, icon_size(control->Attributes));
            SendMessageW(control->Window, BM_SETIMAGE, IMAGE_ICON, (LPARAM)control->Icon);
        } else if (control->Attributes & BUTTON_BITMAP) {
            control->Bitmap = load_bitmap(dialog, raw, scale(dialog, width), scale(dialog, height),
                                          (control->Attributes & IMAGE_FIXED) != 0);
            SendMessageW(control->Window, BM_SETIMAGE, IMAGE_BITMAP, (LPARAM)control->Bitmap);
        }
        if (control->Attributes & BUTTON_SHIELD)
            SendMessageW(control->Window, BCM_SETSHIELD, 0, TRUE);
        break;
    }
    case KIND_LINE:
        control->Window = CreateWindowExW(0, L"Static", L"",
                                          WS_CHILD | WS_CLIPSIBLINGS | SS_ETCHEDHORZ |
                                              (control->Attributes & CONTROL_VISIBLE ? WS_VISIBLE : 0),
                                          scale(dialog, x), scale(dialog, y), scale(dialog, width), 2, dialog->Window,
                                          (HMENU)(UINT_PTR)id, MimeMsiModule, nullptr);
        break;
    case KIND_BITMAP: {
        BOOL fixed = (control->Attributes & IMAGE_FIXED) != 0;
        control->Bitmap = load_bitmap(dialog, raw, scale(dialog, width), scale(dialog, height), fixed);
        control->Window = child(control, L"Static", L"", SS_BITMAP | SS_CENTERIMAGE | WS_CLIPSIBLINGS, edge, id, x, y, width,
                                height);
        SendMessageW(control->Window, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)control->Bitmap);
        break;
    }
    case KIND_ICON:
        control->Icon = load_icon(dialog, raw, icon_size(control->Attributes));
        control->Window = child(control, L"Static", L"", SS_ICON | SS_CENTERIMAGE | SS_REALSIZEIMAGE, edge, id, x, y, width,
                                height);
        SendMessageW(control->Window, STM_SETIMAGE, IMAGE_ICON, (LPARAM)control->Icon);
        break;
    case KIND_PROGRESS:
        control->Window = child(control, PROGRESS_CLASSW, L"", control->Attributes & PROGRESS_BLOCKS ? 0 : PBS_SMOOTH, edge,
                                id, x, y, width, height);
        SendMessageW(control->Window, PBM_SETRANGE32, 0, 10000);
        break;
    case KIND_SCROLLABLE:
        LoadLibraryW(L"riched20.dll");
        control->Window = child(control, L"RichEdit20W", L"",
                                ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER, edge, id, x, y, width,
                                height);
        if (control->Window)
            set_rich_text(control->Window, control->Text ? control->Text : L"");
        break;
    case KIND_CHECK:
        control->Shown = format_text(dialog, raw);
        control->Window = child(control, L"Button", control->Shown, BS_AUTOCHECKBOX | BS_MULTILINE, right, id, x, y, width,
                                height);
        if (control->Property && *control->Property)
            load_options(control, L"CheckBox", control->Property);
        break;
    case KIND_RADIO: {
        PWSTR property = bound_property(control);
        if (control->Attributes & RADIO_BORDER) {
            control->Shown = format_text(dialog, raw);
            control->Window = child(control, L"Button", control->Shown, BS_GROUPBOX, 0, id, x, y, width, height);
        }
        if (property)
            load_options(control, L"RadioButton", property);
        MimeMsiFree(property);
        for (ULONG i = 0; i < control->OptionCount; i++) {
            OPTION *option = &control->Options[i];
            ULONG row = option->Id;
            PWSTR raw_label = option_text(control, L"RadioButton", row, L"Text");
            PWSTR label = format_text(dialog, strip_style(dialog, raw_label, nullptr));
            option->Id = dialog->NextId++;
            option->Window = child(control, L"Button", label, BS_AUTORADIOBUTTON | BS_MULTILINE | (i ? 0 : WS_GROUP),
                                   right, option->Id, x + option_integer(control, L"RadioButton", row, L"X"),
                                   y + option_integer(control, L"RadioButton", row, L"Y"),
                                   option_integer(control, L"RadioButton", row, L"Width"),
                                   option_integer(control, L"RadioButton", row, L"Height"));
            MimeMsiFree(raw_label);
            MimeMsiFree(label);
        }
        break;
    }
    case KIND_EDIT:
    case KIND_PATH:
        control->Window = child(control, L"Edit", L"", ES_AUTOHSCROLL | ES_LEFT, WS_EX_CLIENTEDGE | right, id, x, y, width,
                                height);
        if (control->Kind == KIND_EDIT && raw[0] == L'{' && to_integer(raw + 1) > 0)
            SendMessageW(control->Window, EM_LIMITTEXT, (WPARAM)to_integer(raw + 1), 0);
        break;
    case KIND_COMBO:
    case KIND_LIST: {
        BOOL combo = control->Kind == KIND_COMBO;
        PCWSTR table = combo ? L"ComboBox" : L"ListBox";
        control->Window = child(control, combo ? L"ComboBox" : L"ListBox", L"",
                                combo ? CBS_DROPDOWNLIST | WS_VSCROLL : LBS_NOTIFY | WS_VSCROLL | WS_BORDER,
                                combo ? 0 : WS_EX_CLIENTEDGE, id, x, y, width, height);
        PWSTR property = bound_property(control);
        if (property)
            load_options(control, table, property);
        MimeMsiFree(property);
        for (ULONG i = 0; i < control->OptionCount; i++) {
            PWSTR raw_label = option_text(control, table, control->Options[i].Id, L"Text");
            PWSTR label = format_text(dialog, *raw_label ? raw_label : control->Options[i].Value);
            SendMessageW(control->Window, combo ? CB_ADDSTRING : LB_ADDSTRING, 0, (LPARAM)label);
            MimeMsiFree(raw_label);
            MimeMsiFree(label);
        }
        break;
    }
    case KIND_GROUP:
        control->Shown = format_text(dialog, raw);
        control->Window = child(control, L"Button", control->Shown, BS_GROUPBOX, 0, id, x, y, width, height);
        break;
    case KIND_DIRECTORY_COMBO:
        control->Window = child(control, L"ComboBox", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, id, x, y, width, height);
        break;
    case KIND_DIRECTORY_LIST:
        control->Window = child(control, WC_LISTVIEWW, L"", LVS_LIST | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER,
                                WS_EX_CLIENTEDGE, id, x, y, width, height);
        break;
    case KIND_VOLUMES:
        control->Window = child(control, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | WS_BORDER, WS_EX_CLIENTEDGE, id, x,
                                y, width, height);
        if (control->Window)
            fill_volumes(control);
        break;
    default:
        control->Window = child(control, L"Static", L"", SS_LEFT, edge, id, x, y, width, height);
        break;
    }
}

static BOOL takes_focus(const CONTROL *control)
{
    switch (control->Kind) {
    case KIND_TEXT: case KIND_LINE: case KIND_BITMAP: case KIND_ICON: case KIND_PROGRESS: case KIND_GROUP: case KIND_OTHER:
        return FALSE;
    }
    return TRUE;
}

static HWND focus_window(const CONTROL *control)
{
    return control->Kind == KIND_RADIO && control->OptionCount ? control->Options[0].Window : control->Window;
}

static void set_default(DIALOG *dialog, CONTROL *control)
{
    for (CONTROL *other = dialog->Controls; other; other = other->Next)
        if (other->Kind == KIND_BUTTON && other->Window && other->Id == dialog->DefaultId && other != control)
            SendMessageW(other->Window, BM_SETSTYLE, BS_PUSHBUTTON | (GetWindowLongW(other->Window, GWL_STYLE) & 0xfff0), TRUE);
    dialog->DefaultId = control ? control->Id : 0;
    if (control && control->Kind == KIND_BUTTON && control->Window)
        SendMessageW(control->Window, BM_SETSTYLE, BS_DEFPUSHBUTTON | (GetWindowLongW(control->Window, GWL_STYLE) & 0xfff0),
                     TRUE);
}

static void show_control(CONTROL *control, BOOL show)
{
    if (control->Window)
        ShowWindow(control->Window, show ? SW_SHOWNA : SW_HIDE);
    for (ULONG i = 0; i < control->OptionCount; i++)
        if (control->Options[i].Window)
            ShowWindow(control->Options[i].Window, show ? SW_SHOWNA : SW_HIDE);
}

static void enable_control(CONTROL *control, BOOL enable)
{
    if (control->Window)
        EnableWindow(control->Window, enable);
    for (ULONG i = 0; i < control->OptionCount; i++)
        if (control->Options[i].Window)
            EnableWindow(control->Options[i].Window, enable);
}

static void apply_conditions(DIALOG *dialog)
{
    typedef struct {
        CONTROL *Control;
        PWSTR Action, Condition;
    } RULE;
    RULE *rules = nullptr;
    ULONG count = 0;
    lock();
    MIME_MSI_DATABASE *database = dialog->Package->Database;
    MIME_MSI_TABLE *table;
    if (!MimeMsiLoadTable(database, L"ControlCondition", &table) && table->Rows) {
        rules = MimeMsiAllocate(table->Rows * sizeof(RULE));
        for (ULONG row = 0; rules && row < table->Rows; row++) {
            if (wcscmp(cell_text(database, table, row, L"Dialog_"), dialog->Name))
                continue;
            CONTROL *control = find_control(dialog, cell_text(database, table, row, L"Control_"));
            if (!control)
                continue;
            rules[count].Control = control;
            rules[count].Action = MimeMsiDuplicate(cell_text(database, table, row, L"Action"));
            rules[count++].Condition = MimeMsiDuplicate(cell_text(database, table, row, L"Condition"));
        }
    }
    unlock();
    for (ULONG i = 0; i < count; i++) {
        RULE *rule = &rules[i];
        if (rule->Action && condition_true(dialog, rule->Condition)) {
            if (!wcscmp(rule->Action, L"Show"))
                show_control(rule->Control, TRUE);
            else if (!wcscmp(rule->Action, L"Hide"))
                show_control(rule->Control, FALSE);
            else if (!wcscmp(rule->Action, L"Enable"))
                enable_control(rule->Control, TRUE);
            else if (!wcscmp(rule->Action, L"Disable"))
                enable_control(rule->Control, FALSE);
            else if (!wcscmp(rule->Action, L"Default"))
                set_default(dialog, rule->Control);
        }
        MimeMsiFree(rule->Action);
        MimeMsiFree(rule->Condition);
    }
    MimeMsiFree(rules);
}

/* brings the controls in line with the properties: their texts, what the bound ones show, their conditions. */
static void refresh(DIALOG *dialog)
{
    if (dialog->Updating || !dialog->Window)
        return;
    dialog->Updating = TRUE;
    for (CONTROL *control = dialog->Controls; control; control = control->Next) {
        if (!control->Window && !control->OptionCount)
            continue;
        BOOL image = control->Kind == KIND_BUTTON && (control->Attributes & (BUTTON_ICON | BUTTON_BITMAP));
        if ((control->Kind == KIND_TEXT || control->Kind == KIND_BUTTON || control->Kind == KIND_CHECK ||
             control->Kind == KIND_GROUP) && !image && control->Text && wcschr(control->Text, L'[')) {
            PWSTR text = format_text(dialog, strip_style(dialog, control->Text, nullptr));
            if (text && (!control->Shown || wcscmp(text, control->Shown))) {
                MimeMsiFree(control->Shown);
                control->Shown = text;
                SetWindowTextW(control->Window, text);
            } else
                MimeMsiFree(text);
        }
        if (!control->Property || !*control->Property)
            continue;
        PWSTR value = bound_value(control);
        if (!value)
            continue;
        switch (control->Kind) {
        case KIND_CHECK:
            SendMessageW(control->Window, BM_SETCHECK, *value ? BST_CHECKED : BST_UNCHECKED, 0);
            break;
        case KIND_RADIO:
            for (ULONG i = 0; i < control->OptionCount; i++)
                SendMessageW(control->Options[i].Window, BM_SETCHECK,
                             !wcscmp(control->Options[i].Value, value) ? BST_CHECKED : BST_UNCHECKED, 0);
            break;
        case KIND_EDIT:
        case KIND_PATH: {
            int length = GetWindowTextLengthW(control->Window);
            PWSTR shown = MimeMsiAllocate(((SIZE_T)length + 1) * sizeof(WCHAR));
            if (shown) {
                GetWindowTextW(control->Window, shown, length + 1);
                if (wcscmp(shown, value))
                    SetWindowTextW(control->Window, value);
                MimeMsiFree(shown);
            }
            break;
        }
        case KIND_COMBO:
        case KIND_LIST:
            for (ULONG i = 0; i < control->OptionCount; i++)
                if (!wcscmp(control->Options[i].Value, value))
                    SendMessageW(control->Window, control->Kind == KIND_COMBO ? CB_SETCURSEL : LB_SETCURSEL, i, 0);
            break;
        case KIND_DIRECTORY_COMBO:
        case KIND_DIRECTORY_LIST:
            if (!control->Shown || wcscmp(control->Shown, value)) {
                MimeMsiFree(control->Shown);
                control->Shown = MimeMsiDuplicate(value);
                if (control->Kind == KIND_DIRECTORY_COMBO)
                    fill_directory_combo(control, value);
                else
                    fill_directory_list(control, value);
            }
            break;
        }
        MimeMsiFree(value);
    }
    apply_conditions(dialog);
    dialog->Updating = FALSE;
}

static UINT run_dialog(MSIHANDLE handle, MIME_MSI_PACKAGE *package, PCWSTR name, DIALOG *parent, UINT *result);

static UINT error_result(PCWSTR argument)
{
    static const struct {
        PCWSTR Name;
        UINT Button;
    } RESULTS[] = {{L"ErrorOk", IDOK}, {L"ErrorCancel", IDCANCEL}, {L"ErrorAbort", IDABORT}, {L"ErrorRetry", IDRETRY},
                   {L"ErrorIgnore", IDIGNORE}, {L"ErrorYes", IDYES}, {L"ErrorNo", IDNO}};
    for (ULONG i = 0; i < RTL_NUMBER_OF(RESULTS); i++)
        if (!wcscmp(argument, RESULTS[i].Name))
            return RESULTS[i].Button;
    return 0;
}

static void end_dialog(DIALOG *dialog, UINT result)
{
    dialog->Result = result;
    dialog->Finished = TRUE;
}

/* the directory controls of the dialog all edit one property, the path the browse dialog walks. */
static CONTROL *directory_control(DIALOG *dialog)
{
    for (CONTROL *control = dialog->Controls; control; control = control->Next)
        if (control->Kind == KIND_DIRECTORY_LIST)
            return control;
    return nullptr;
}

/* returns FALSE when the events after this one are not to run. */
static BOOL dispatch_event(DIALOG *dialog, PCWSTR event, PCWSTR argument)
{
    SIZE_T length = wcslen(event);
    if (event[0] == L'[' && length > 2 && event[length - 1] == L']') {
        PWSTR name = MimeMsiDuplicate(event + 1);
        if (name) {
            name[length - 2] = 0;
            set_property(dialog, name, !wcscmp(argument, L"{}") ? L"" : argument);
            MimeMsiFree(name);
        }
    } else if (!wcscmp(event, L"EndDialog")) {
        UINT button = error_result(argument);
        if (button) {
            dialog->ErrorResult = button;
            end_dialog(dialog, RESULT_ERROR);
        } else
            end_dialog(dialog, !wcscmp(argument, L"Exit") ? RESULT_EXIT : !wcscmp(argument, L"Retry") ? RESULT_RETRY :
                               !wcscmp(argument, L"Ignore") ? RESULT_IGNORE : RESULT_RETURN);
    } else if (!wcscmp(event, L"NewDialog")) {
        MimeMsiFree(dialog->Following);
        dialog->Following = MimeMsiDuplicate(argument);
        end_dialog(dialog, RESULT_RETURN);
    } else if (!wcscmp(event, L"SpawnDialog")) {
        UINT result = RESULT_RETURN;
        run_dialog(dialog->Handle, dialog->Package, argument, dialog, &result);
        /* leaving the installation from a dialog on top leaves it from the ones under it. */
        if (result == RESULT_EXIT || result == RESULT_RETRY || result == RESULT_IGNORE) {
            MimeMsiFree(dialog->Following);
            dialog->Following = nullptr;
            end_dialog(dialog, result);
            return FALSE;
        }
    } else if (!wcscmp(event, L"DoAction")) {
        MsiDoActionW(dialog->Handle, argument);
    } else if (!wcscmp(event, L"SetTargetPath")) {
        PWSTR path = get_property(dialog, argument);
        lock();
        UINT error = path ? MimeMsiSetTargetPath(dialog->Package, argument, path) : ERROR_NOT_ENOUGH_MEMORY;
        unlock();
        MimeMsiFree(path);
        if (error)
            return FALSE;
    } else if (!wcscmp(event, L"Reset")) {
        for (MIME_MSI_PROPERTY *saved = dialog->Saved; saved; saved = saved->Next)
            set_property(dialog, saved->Name, saved->Value);
    } else if (!wcscmp(event, L"Reinstall")) {
        set_property(dialog, L"REINSTALL", argument);
    } else if (!wcscmp(event, L"ReinstallMode")) {
        set_property(dialog, L"REINSTALLMODE", argument);
    } else if (!wcscmp(event, L"Remove")) {
        set_property(dialog, L"REMOVE", argument);
    } else if (!wcscmp(event, L"AddLocal")) {
        set_property(dialog, L"ADDLOCAL", argument);
    } else if (!wcscmp(event, L"AddSource")) {
        set_property(dialog, L"ADDSOURCE", argument);
    } else if (!wcscmp(event, L"SetInstallLevel")) {
        MsiSetInstallLevel(dialog->Handle, to_integer(argument));
    } else if (!wcscmp(event, L"DirectoryListUp") || !wcscmp(event, L"DirectoryListNew")) {
        CONTROL *list = directory_control(dialog);
        PWSTR path = list ? bound_value(list) : nullptr;
        PWSTR changed = nullptr;
        if (path && !wcscmp(event, L"DirectoryListUp"))
            changed = parent_path(path);
        else if (path) {
            /* the text is "short name|long name", the folder is made when the files are installed. */
            PWSTR folder = interface_text(dialog, L"NewFolder", L"New Folder");
            PCWSTR long_name = folder && wcschr(folder, L'|') ? wcschr(folder, L'|') + 1 : folder;
            PWSTR base = with_backslash(path);
            PWSTR joined = base && long_name ? MimeMsiJoinPath(base, long_name) : nullptr;
            changed = joined ? with_backslash(joined) : nullptr;
            MimeMsiFree(joined);
            MimeMsiFree(base);
            MimeMsiFree(folder);
        }
        if (changed)
            set_bound_value(list, changed);
        MimeMsiFree(changed);
        MimeMsiFree(path);
    }
    return TRUE;
}

static void run_events(DIALOG *dialog, CONTROL *control)
{
    EVENT *events = nullptr;
    ULONG count = 0;
    lock();
    MIME_MSI_DATABASE *database = dialog->Package->Database;
    MIME_MSI_TABLE *table;
    if (!MimeMsiLoadTable(database, L"ControlEvent", &table) && table->Rows) {
        events = MimeMsiAllocate(table->Rows * sizeof(EVENT));
        for (ULONG row = 0; events && row < table->Rows; row++) {
            if (wcscmp(cell_text(database, table, row, L"Dialog_"), dialog->Name) ||
                wcscmp(cell_text(database, table, row, L"Control_"), control->Name))
                continue;
            EVENT event = {MimeMsiDuplicate(cell_text(database, table, row, L"Event")),
                           MimeMsiDuplicate(cell_text(database, table, row, L"Argument")),
                           MimeMsiDuplicate(cell_text(database, table, row, L"Condition")),
                           cell_integer(table, row, L"Ordering")};
            ULONG at = count++;
            while (at && events[at - 1].Order > event.Order) {
                events[at] = events[at - 1];
                at--;
            }
            events[at] = event;
        }
    }
    unlock();
    BOOL running = TRUE;
    for (ULONG i = 0; i < count; i++) {
        EVENT *event = &events[i];
        if (running && event->Event && event->Argument && condition_true(dialog, event->Condition)) {
            /* the name of a property is taken as written, what it is set to is formatted. */
            PWSTR argument = format_text(dialog, event->Argument);
            if (argument)
                running = dispatch_event(dialog, event->Event, argument);
            MimeMsiFree(argument);
        }
        MimeMsiFree(event->Event);
        MimeMsiFree(event->Argument);
        MimeMsiFree(event->Condition);
    }
    MimeMsiFree(events);
    refresh(dialog);
}

static CONTROL *control_of_id(DIALOG *dialog, UINT id, ULONG *option)
{
    for (CONTROL *control = dialog->Controls; control; control = control->Next) {
        *option = UINT32_MAX;
        if (control->Id == id)
            return control;
        for (ULONG i = 0; i < control->OptionCount; i++)
            if (control->Options[i].Window && control->Options[i].Id == id) {
                *option = i;
                return control;
            }
    }
    return nullptr;
}

static void press(DIALOG *dialog, PCWSTR name)
{
    CONTROL *control = find_control(dialog, name);
    if (control && control->Window && IsWindowEnabled(control->Window))
        run_events(dialog, control);
}

static void on_command(DIALOG *dialog, UINT id, UINT code, HWND window)
{
    if (dialog->Updating)
        return;
    ULONG option;
    CONTROL *control = control_of_id(dialog, id, &option);
    if (!control) {
        /* enter and escape of the keyboard, which come without a control. */
        if (id == IDCANCEL && !window)
            press(dialog, dialog->Cancel);
        else if (id == IDOK && !window)
            press(dialog, dialog->Default);
        return;
    }
    switch (control->Kind) {
    case KIND_BUTTON:
        if (code == BN_CLICKED)
            run_events(dialog, control);
        break;
    case KIND_CHECK:
        if (code == BN_CLICKED) {
            BOOL checked = SendMessageW(control->Window, BM_GETCHECK, 0, 0) == BST_CHECKED;
            PCWSTR value = control->OptionCount && *control->Options[0].Value ? control->Options[0].Value : L"1";
            set_bound_value(control, checked ? value : L"");
            run_events(dialog, control);
        }
        break;
    case KIND_RADIO:
        if (code == BN_CLICKED && option != UINT32_MAX) {
            set_bound_value(control, control->Options[option].Value);
            run_events(dialog, control);
        }
        break;
    case KIND_EDIT:
    case KIND_PATH:
        if (code == EN_CHANGE) {
            int length = GetWindowTextLengthW(control->Window);
            PWSTR text = MimeMsiAllocate(((SIZE_T)length + 1) * sizeof(WCHAR));
            if (text) {
                GetWindowTextW(control->Window, text, length + 1);
                set_bound_value(control, text);
                MimeMsiFree(text);
                refresh(dialog);
            }
        }
        break;
    case KIND_COMBO:
    case KIND_LIST:
        if (code == (control->Kind == KIND_COMBO ? CBN_SELCHANGE : LBN_SELCHANGE)) {
            LRESULT selected = SendMessageW(control->Window, control->Kind == KIND_COMBO ? CB_GETCURSEL : LB_GETCURSEL, 0, 0);
            if (selected >= 0 && (ULONG)selected < control->OptionCount) {
                set_bound_value(control, control->Options[selected].Value);
                run_events(dialog, control);
            }
        }
        break;
    case KIND_DIRECTORY_COMBO:
        if (code == CBN_SELCHANGE) {
            LRESULT selected = SendMessageW(control->Window, CB_GETCURSEL, 0, 0);
            LRESULT length = selected >= 0 ? SendMessageW(control->Window, CB_GETLBTEXTLEN, (WPARAM)selected, 0) : -1;
            PWSTR path = length >= 0 ? MimeMsiAllocate(((SIZE_T)length + 1) * sizeof(WCHAR)) : nullptr;
            if (path) {
                SendMessageW(control->Window, CB_GETLBTEXT, (WPARAM)selected, (LPARAM)path);
                set_bound_value(control, path);
                MimeMsiFree(path);
                refresh(dialog);
            }
        }
        break;
    }
}

static void on_notify(DIALOG *dialog, NMHDR *header)
{
    ULONG option;
    CONTROL *control = control_of_id(dialog, (UINT)header->idFrom, &option);
    if (!control || control->Kind != KIND_DIRECTORY_LIST || header->code != NM_DBLCLK)
        return;
    LRESULT selected = SendMessageW(control->Window, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    if (selected < 0)
        return;
    WCHAR name[MAX_PATH];
    LVITEMW item = {.iSubItem = 0, .pszText = name, .cchTextMax = MAX_PATH};
    SendMessageW(control->Window, LVM_GETITEMTEXTW, (WPARAM)selected, (LPARAM)&item);
    PWSTR path = bound_value(control);
    PWSTR base = path ? with_backslash(path) : nullptr;
    PWSTR joined = base ? MimeMsiJoinPath(base, name) : nullptr;
    PWSTR changed = joined ? with_backslash(joined) : nullptr;
    if (changed)
        set_bound_value(control, changed);
    MimeMsiFree(changed);
    MimeMsiFree(joined);
    MimeMsiFree(base);
    MimeMsiFree(path);
    refresh(dialog);
}

static LRESULT CALLBACK dialog_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    DIALOG *dialog = (DIALOG *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (dialog) {
        switch (message) {
        case WM_COMMAND:
            on_command(dialog, LOWORD(wparam), HIWORD(wparam), (HWND)lparam);
            return 0;
        case WM_NOTIFY:
            on_notify(dialog, (NMHDR *)lparam);
            return 0;
        case WM_CLOSE:
            press(dialog, dialog->Cancel);
            return 0;
        case DM_GETDEFID:
            return dialog->DefaultId ? MAKELRESULT(dialog->DefaultId, DC_HASDEFID) : 0;
        case DM_SETDEFID:
            return TRUE;
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

/* the order of the tab key is the chain of Control_Next from the first control, which the order of the windows follows. */
static void order_controls(DIALOG *dialog)
{
    HWND previous = HWND_TOP;
    for (CONTROL *control = find_control(dialog, dialog->First); control && !control->Chained;
         control = find_control(dialog, control->Follower)) {
        control->Chained = TRUE;
        if (!takes_focus(control))
            continue;
        if (control->Window) {
            if (control->Kind != KIND_RADIO || !control->OptionCount)
                SetWindowLongW(control->Window, GWL_STYLE, GetWindowLongW(control->Window, GWL_STYLE) | WS_TABSTOP);
            SetWindowPos(control->Window, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            previous = control->Window;
        }
        for (ULONG i = 0; i < control->OptionCount; i++) {
            HWND option = control->Options[i].Window;
            if (!option)
                continue;
            if (!i)
                SetWindowLongW(option, GWL_STYLE, GetWindowLongW(option, GWL_STYLE) | WS_TABSTOP);
            SetWindowPos(option, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            previous = option;
        }
    }
    for (CONTROL *control = dialog->Controls; control; control = control->Next)
        if ((control->Kind == KIND_BITMAP || control->Kind == KIND_LINE) && control->Window)
            SetWindowPos(control->Window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void focus_first(DIALOG *dialog)
{
    for (CONTROL *control = find_control(dialog, dialog->First); control; control = find_control(dialog, control->Follower)) {
        HWND window = focus_window(control);
        if (takes_focus(control) && window && IsWindowVisible(window) && IsWindowEnabled(window)) {
            SetFocus(window);
            return;
        }
        /* a chain is a ring, once around is enough. */
        if (!control->Chained)
            return;
        control->Chained = FALSE;
    }
}

static BOOL create_window(DIALOG *dialog)
{
    if (!class_registered) {
        INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_PROGRESS_CLASS | ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSEXW class = {.cbSize = sizeof(class), .lpfnWndProc = dialog_procedure, .hInstance = MimeMsiModule,
                             .hCursor = LoadCursorW(nullptr, IDC_ARROW), .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
                             .hIcon = LoadIconW(nullptr, IDI_APPLICATION), .lpszClassName = DIALOG_CLASS};
        if (!RegisterClassExW(&class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return FALSE;
        class_registered = TRUE;
    }
    HDC screen = GetDC(nullptr);
    dialog->Unit = MulDiv(12, GetDeviceCaps(screen, LOGPIXELSY), 72);
    ReleaseDC(nullptr, screen);
    PWSTR font = get_property(dialog, L"DefaultUIFont");
    STYLE *style = font && *font ? find_style(dialog, font, wcslen(font)) : nullptr;
    MimeMsiFree(font);
    dialog->Font = style && style->Font ? style->Font : GetStockObject(DEFAULT_GUI_FONT);
    DWORD style_bits = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    if (dialog->Attributes & DIALOG_MINIMIZE)
        style_bits |= WS_MINIMIZEBOX;
    RECT frame = {0, 0, scale(dialog, dialog->Width), scale(dialog, dialog->Height)};
    AdjustWindowRectEx(&frame, style_bits, FALSE, WS_EX_CONTROLPARENT);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int width = frame.right - frame.left, height = frame.bottom - frame.top;
    int x = work.left + MulDiv(work.right - work.left - width, dialog->Horizontal, 100);
    int y = work.top + MulDiv(work.bottom - work.top - height, dialog->Vertical, 100);
    PWSTR title = format_text(dialog, dialog->Title);
    HWND owner = dialog->Parent ? dialog->Parent->Window : session_owner;
    dialog->Window = CreateWindowExW(WS_EX_CONTROLPARENT, DIALOG_CLASS, title, style_bits, x, y, width, height, owner,
                                     nullptr, MimeMsiModule, nullptr);
    MimeMsiFree(title);
    if (!dialog->Window)
        return FALSE;
    SetWindowLongPtrW(dialog->Window, GWLP_USERDATA, (LONG_PTR)dialog);
    for (CONTROL *control = dialog->Controls; control; control = control->Next) {
        create_control(control);
        /* what the controls of the dialog edit is kept, for the dialog to put back when asked. */
        PWSTR name = bound_property(control);
        if (name && *name) {
            MIME_MSI_PROPERTY *saved = MimeMsiAllocate(sizeof(*saved));
            if (saved) {
                saved->Name = MimeMsiDuplicate(name);
                saved->Value = get_property(dialog, name);
                saved->Next = dialog->Saved;
                dialog->Saved = saved;
            }
        }
        MimeMsiFree(name);
    }
    order_controls(dialog);
    set_default(dialog, find_control(dialog, dialog->Default));
    refresh(dialog);
    return TRUE;
}

static void pump(void)
{
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            PostQuitMessage((int)message.wParam);
            break;
        }
        if (modeless && modeless->Window && IsDialogMessageW(modeless->Window, &message))
            continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

static void close_modeless(void)
{
    if (modeless) {
        DIALOG *dialog = modeless;
        modeless = nullptr;
        destroy_dialog(dialog);
    }
}

/* shows one dialog until it ends. the dialog a NewDialog event names is left in *following for the caller. */
static UINT show_modal(DIALOG *dialog)
{
    HWND owner = dialog->Parent ? dialog->Parent->Window : nullptr;
    if (owner)
        EnableWindow(owner, FALSE);
    ShowWindow(dialog->Window, SW_SHOW);
    SetForegroundWindow(dialog->Window);
    focus_first(dialog);
    MSG message;
    while (!dialog->Finished) {
        int got = GetMessageW(&message, nullptr, 0, 0);
        if (got <= 0) {
            if (!got)
                PostQuitMessage((int)message.wParam);
            end_dialog(dialog, RESULT_EXIT);
            break;
        }
        if (!IsDialogMessageW(dialog->Window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    return dialog->Result;
}

static UINT run_dialog(MSIHANDLE handle, MIME_MSI_PACKAGE *package, PCWSTR name, DIALOG *parent, UINT *result)
{
    PWSTR current = MimeMsiDuplicate(name);
    UINT error = current ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
    *result = RESULT_RETURN;
    while (!error && current) {
        lock();
        DIALOG *dialog = load_dialog(handle, package, current);
        unlock();
        MimeMsiFree(current);
        current = nullptr;
        if (!dialog)
            return ERROR_FUNCTION_FAILED;
        dialog->Parent = parent;
        BOOL modal = (dialog->Attributes & DIALOG_MODAL) || parent;
        /* the modal dialogs of a wizard are not shown below the full interface. */
        if (modal && session_level < INSTALLUILEVEL_FULL && !parent) {
            destroy_dialog(dialog);
            return ERROR_SUCCESS;
        }
        if (!parent)
            close_modeless();
        if (!create_window(dialog)) {
            destroy_dialog(dialog);
            return ERROR_FUNCTION_FAILED;
        }
        if (!modal) {
            modeless = dialog;
            cancel_requested = FALSE;
            ShowWindow(dialog->Window, SW_SHOW);
            SetForegroundWindow(dialog->Window);
            UpdateWindow(dialog->Window);
            pump();
            return ERROR_SUCCESS;
        }
        *result = show_modal(dialog);
        if (dialog->Result == RESULT_ERROR)
            *result = dialog->ErrorResult | 0x100;
        current = dialog->Following;
        dialog->Following = nullptr;
        destroy_dialog(dialog);
    }
    return error;
}

BOOL MimeMsiDialogExists(MIME_MSI_PACKAGE *package, PCWSTR name)
{
    MIME_MSI_TABLE *table;
    if (!session_active || MimeMsiLoadTable(package->Database, L"Dialog", &table))
        return FALSE;
    for (ULONG row = 0; row < table->Rows; row++)
        if (!wcscmp(cell_text(package->Database, table, row, L"Dialog"), name))
            return TRUE;
    return FALSE;
}

UINT MimeMsiDialogAction(MSIHANDLE handle, MIME_MSI_PACKAGE *package, PCWSTR name)
{
    UINT result;
    UINT error = run_dialog(handle, package, name, nullptr, &result);
    if (error)
        return error;
    switch (result) {
    case RESULT_EXIT: return ERROR_INSTALL_USEREXIT;
    case RESULT_RETRY: return ERROR_INSTALL_SUSPEND;
    }
    return ERROR_SUCCESS;
}

void MimeMsiDialogBegin(UINT level, HWND owner)
{
    session_active = level >= INSTALLUILEVEL_REDUCED;
    session_level = level;
    session_owner = owner;
    cancel_requested = FALSE;
}

void MimeMsiDialogEnd(void)
{
    close_modeless();
    session_active = FALSE;
}

HWND MimeMsiDialogOwner(void)
{
    return modeless ? modeless->Window : nullptr;
}

static void publish(DIALOG *dialog, PCWSTR event, PCWSTR text)
{
    for (MAPPING *mapping = dialog->Mappings; mapping; mapping = mapping->Next) {
        CONTROL *control = find_control(dialog, mapping->Control);
        if (!control || !control->Window || wcscmp(mapping->Event, event) || wcscmp(mapping->Attribute, L"Text"))
            continue;
        if (control->Shown && !wcscmp(control->Shown, text))
            continue;
        MimeMsiFree(control->Shown);
        control->Shown = MimeMsiDuplicate(text);
        SetWindowTextW(control->Window, text);
    }
}

static void show_progress(DIALOG *dialog)
{
    if (dialog->Done < 0)
        dialog->Done = 0;
    if (dialog->Done > dialog->Total)
        dialog->Done = dialog->Total;
    int position = dialog->Total > 0 ? (int)(dialog->Done * 10000 / dialog->Total) : 0;
    if (position == dialog->Position)
        return;
    dialog->Position = position;
    for (MAPPING *mapping = dialog->Mappings; mapping; mapping = mapping->Next) {
        CONTROL *control = find_control(dialog, mapping->Control);
        if (control && control->Window && control->Kind == KIND_PROGRESS && !wcscmp(mapping->Event, L"SetProgress"))
            SendMessageW(control->Window, PBM_SETPOS, (WPARAM)position, 0);
    }
}

/*
 * the bytes of the files as they are written, which happens with the lock held: the bar is redrawn and nothing else of
 * the dialog runs. a size starts the count, an amount adds to it.
 */
void MimeMsiDialogFileProgress(BOOL start, ULONGLONG bytes)
{
    DIALOG *dialog = modeless;
    if (!dialog)
        return;
    if (start) {
        dialog->Total = (LONGLONG)bytes;
        dialog->Done = 0;
        dialog->Backward = dialog->StepOnData = FALSE;
        dialog->Position = -1;
    } else
        dialog->Done += (LONGLONG)bytes;
    int before = dialog->Position;
    show_progress(dialog);
    for (MAPPING *mapping = dialog->Mappings; mapping && before != dialog->Position; mapping = mapping->Next) {
        CONTROL *control = find_control(dialog, mapping->Control);
        if (control && control->Window && control->Kind == KIND_PROGRESS)
            UpdateWindow(control->Window);
    }
}

static PWSTR record_text(MSIHANDLE record, UINT field)
{
    DWORD size = 0;
    if (MsiRecordGetStringW(record, field, (LPWSTR)L"", &size) != ERROR_MORE_DATA)
        return MimeMsiDuplicate(L"");
    PWSTR text = MimeMsiAllocate(((SIZE_T)size + 1) * sizeof(WCHAR));
    size++;
    if (text && MsiRecordGetStringW(record, field, text, &size))
        text[0] = 0;
    return text;
}

static int record_integer(MSIHANDLE record, UINT field)
{
    int value = MsiRecordGetInteger(record, field);
    return value == MSI_NULL_INTEGER ? 0 : value;
}

/* an error asked of the dialog the ErrorDialog property names, whose buttons are named after the answers. */
static int error_dialog(MSIHANDLE install, MIME_MSI_PACKAGE *package, UINT type, PCWSTR text)
{
    static const WCHAR BUTTONS[6][4] = {L"O", L"OC", L"ARI", L"YNC", L"YN", L"RC"};
    lock();
    PWSTR name = MimeMsiDuplicate(MimeMsiGetProperty(package, L"ErrorDialog"));
    DIALOG *dialog = name && *name ? load_dialog(install, package, name) : nullptr;
    unlock();
    MimeMsiFree(name);
    if (!dialog)
        return 0;
    dialog->Parent = modeless;
    if (!(dialog->Attributes & DIALOG_ERROR) || (type & 0xf) > 5 || !create_window(dialog)) {
        destroy_dialog(dialog);
        return 0;
    }
    CONTROL *message = find_control(dialog, L"ErrorText");
    if (message && message->Window) {
        MimeMsiFree(message->Shown);
        message->Shown = MimeMsiDuplicate(text);
        SetWindowTextW(message->Window, text);
    }
    PCWSTR wanted = BUTTONS[type & 0xf];
    ULONG shown = (ULONG)wcslen(wanted);
    int gap = scale(dialog, 8), total = 0;
    for (CONTROL *control = dialog->Controls; control; control = control->Next) {
        if (control->Kind != KIND_BUTTON || wcslen(control->Name) != 1 || !wcschr(L"ACINORY", control->Name[0]))
            continue;
        BOOL used = wcschr(wanted, control->Name[0]) != nullptr;
        show_control(control, used);
        if (used)
            total += scale(dialog, control->Width);
    }
    RECT client;
    GetClientRect(dialog->Window, &client);
    int x = (client.right - total - gap * (int)(shown ? shown - 1 : 0)) / 2;
    ULONG chosen = (type >> 8) & 0xf;
    for (ULONG i = 0; i < shown; i++) {
        WCHAR key[2] = {wanted[i], 0};
        CONTROL *control = find_control(dialog, key);
        if (!control || !control->Window)
            continue;
        SetWindowPos(control->Window, nullptr, x, scale(dialog, control->Y), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        x += scale(dialog, control->Width) + gap;
        if (i == (chosen < shown ? chosen : 0)) {
            set_default(dialog, control);
            MimeMsiFree(dialog->First);
            dialog->First = MimeMsiDuplicate(key);
            MimeMsiFree(dialog->Default);
            dialog->Default = MimeMsiDuplicate(key);
            control->Chained = TRUE;
        }
        if (wanted[i] == L'C' || (wanted[i] == L'N' && !wcschr(wanted, L'C')) || shown == 1) {
            MimeMsiFree(dialog->Cancel);
            dialog->Cancel = MimeMsiDuplicate(key);
        }
    }
    show_modal(dialog);
    int answer = dialog->Result == RESULT_ERROR ? (int)dialog->ErrorResult : 0;
    destroy_dialog(dialog);
    return answer;
}

/* a message of the installation, for the dialogs to show. the answer is a button, or 0 when no dialog took it. */
int MimeMsiDialogMessage(MSIHANDLE install, UINT kind, UINT type, MSIHANDLE record, PCWSTR text)
{
    if (!session_active)
        return 0;
    if (kind <= 3) {
        if (session_level < INSTALLUILEVEL_FULL)
            return 0;
        lock();
        MIME_MSI_PACKAGE *package = (void *)MimeMsiGetHandle(install, MIME_MSI_KIND_PACKAGE);
        if (package)
            package->Object.References++;
        unlock();
        if (!package)
            return 0;
        int answer = error_dialog(install, package, type, text ? text : L"");
        lock();
        MimeMsiRelease(&package->Object);
        unlock();
        return answer;
    }
    DIALOG *dialog = modeless;
    if (!dialog)
        return 0;
    switch (kind) {
    case 8: {
        PWSTR description = record_text(record, 2);
        if (description)
            publish(dialog, L"ActionText", description);
        MimeMsiFree(description);
        publish(dialog, L"ActionData", L"");
        break;
    }
    case 9:
        publish(dialog, L"ActionData", text ? text : L"");
        if (dialog->StepOnData) {
            dialog->Done += dialog->Backward ? -dialog->Step : dialog->Step;
            show_progress(dialog);
        }
        break;
    case 10:
        switch (record_integer(record, 1)) {
        case 0:
            dialog->Total = record_integer(record, 2);
            dialog->Backward = record_integer(record, 3) == 1;
            dialog->Done = dialog->Backward ? dialog->Total : 0;
            dialog->StepOnData = FALSE;
            break;
        case 1:
            dialog->Step = record_integer(record, 2);
            dialog->StepOnData = record_integer(record, 3) != 0;
            break;
        case 2:
            dialog->Done += dialog->Backward ? -(LONGLONG)record_integer(record, 2) : record_integer(record, 2);
            break;
        case 3:
            dialog->Total += record_integer(record, 2);
            break;
        }
        show_progress(dialog);
        break;
    default:
        pump();
        return 0;
    }
    pump();
    if (modeless == dialog && dialog->Finished && dialog->Result == RESULT_EXIT) {
        dialog->Finished = FALSE;
        cancel_requested = TRUE;
    }
    return cancel_requested ? IDCANCEL : IDOK;
}

typedef struct MIME_MSI_PREVIEW {
  MIME_MSI_OBJECT Object;
  MIME_MSI_DATABASE *Database;
  PWSTR ActiveDialog;
  PWSTR ActiveControl;
  PWSTR ActiveBillboard;
} MIME_MSI_PREVIEW;

static void destroy_preview(MIME_MSI_OBJECT *object)
{
  MIME_MSI_PREVIEW *preview = (void *)object;

  if (preview->Database) {
    MimeMsiRelease(&preview->Database->Object);
  }

  MimeMsiFree(preview->ActiveDialog);
  MimeMsiFree(preview->ActiveControl);
  MimeMsiFree(preview->ActiveBillboard);
  MimeMsiFree(preview);
}

static BOOL preview_table_has_row(
  MIME_MSI_DATABASE *database,
  PCWSTR table_name,
  PCWSTR col1,
  PCWSTR val1,
  PCWSTR col2,
  PCWSTR val2
)
{
  MIME_MSI_TABLE *table = nullptr;
  if (MimeMsiLoadTable(database, table_name, &table)) {
    return FALSE;
  }

  ULONG c1 = MimeMsiColumn(table, col1, TRUE);
  ULONG c2 = col2 ? MimeMsiColumn(table, col2, TRUE) : UINT32_MAX;
  if (c1 == UINT32_MAX || (col2 && c2 == UINT32_MAX)) {
    return FALSE;
  }

  for (ULONG row = 0; row < table->Rows; row++) {
    PCWSTR v1 = MimeMsiText(database, table, row, c1);
    if (!v1 || wcscmp(v1, val1)) {
      continue;
    }

    if (col2) {
      PCWSTR v2 = MimeMsiText(database, table, row, c2);
      if (!v2 || wcscmp(v2, val2)) {
        continue;
      }
    }

    return TRUE;
  }

  return FALSE;
}

UINT WINAPI MsiEnableUIPreview(MSIHANDLE db_handle, MSIHANDLE *out)
{
  if (!out) {
    return ERROR_INVALID_PARAMETER;
  }

  *out = 0;
  AcquireSRWLockExclusive(&MimeMsiLock);

  MIME_MSI_DATABASE *database =
    (void *)MimeMsiGetHandle(db_handle, MIME_MSI_KIND_DATABASE);

  if (!database) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE;
  }

  MIME_MSI_PREVIEW *preview = MimeMsiAllocate(sizeof(*preview));
  if (!preview) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  preview->Object.Kind = MIME_MSI_KIND_PREVIEW;
  preview->Object.Destroy = destroy_preview;
  preview->Database = database;
  database->Object.References++;

  *out = MimeMsiAddHandle(&preview->Object);
  if (!*out) {
    destroy_preview(&preview->Object);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  ReleaseSRWLockExclusive(&MimeMsiLock);
  return ERROR_SUCCESS;
}

UINT WINAPI MsiPreviewDialogW(MSIHANDLE handle, LPCWSTR dialog_name)
{
  AcquireSRWLockExclusive(&MimeMsiLock);

  MIME_MSI_PREVIEW *preview =
    (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_PREVIEW);

  if (!preview) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE;
  }

  if (!dialog_name || !*dialog_name) {
    MimeMsiFree(preview->ActiveDialog);
    MimeMsiFree(preview->ActiveControl);
    MimeMsiFree(preview->ActiveBillboard);
    preview->ActiveDialog = nullptr;
    preview->ActiveControl = nullptr;
    preview->ActiveBillboard = nullptr;
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_SUCCESS;
  }

  if (!preview_table_has_row(
        preview->Database,
        L"Dialog",
        L"Dialog",
        dialog_name,
        nullptr,
        nullptr
      )) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_FUNCTION_FAILED;
  }

  PWSTR copy = MimeMsiDuplicate(dialog_name);
  if (!copy) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  MimeMsiFree(preview->ActiveDialog);
  MimeMsiFree(preview->ActiveControl);
  MimeMsiFree(preview->ActiveBillboard);
  preview->ActiveDialog = copy;
  preview->ActiveControl = nullptr;
  preview->ActiveBillboard = nullptr;
  ReleaseSRWLockExclusive(&MimeMsiLock);
  return ERROR_SUCCESS;
}

UINT WINAPI MsiPreviewBillboardW(
  MSIHANDLE handle,
  LPCWSTR control_name,
  LPCWSTR billboard
)
{
  if (!control_name || !*control_name) {
    return ERROR_INVALID_PARAMETER;
  }

  AcquireSRWLockExclusive(&MimeMsiLock);

  MIME_MSI_PREVIEW *preview =
    (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_PREVIEW);

  if (!preview) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE;
  }

  if (!preview->ActiveDialog ||
      !preview_table_has_row(
        preview->Database,
        L"Control",
        L"Dialog_",
        preview->ActiveDialog,
        L"Control",
        control_name
      )) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_FUNCTION_FAILED;
  }

  if (!billboard || !*billboard) {
    MimeMsiFree(preview->ActiveControl);
    MimeMsiFree(preview->ActiveBillboard);
    preview->ActiveControl = nullptr;
    preview->ActiveBillboard = nullptr;
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_SUCCESS;
  }

  if (!preview_table_has_row(
        preview->Database,
        L"Billboard",
        L"Billboard",
        billboard,
        nullptr,
        nullptr
      )) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_FUNCTION_FAILED;
  }

  PWSTR ctrl_copy = MimeMsiDuplicate(control_name);
  PWSTR bb_copy = MimeMsiDuplicate(billboard);
  if (!ctrl_copy || !bb_copy) {
    MimeMsiFree(ctrl_copy);
    MimeMsiFree(bb_copy);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  MimeMsiFree(preview->ActiveControl);
  MimeMsiFree(preview->ActiveBillboard);
  preview->ActiveControl = ctrl_copy;
  preview->ActiveBillboard = bb_copy;
  ReleaseSRWLockExclusive(&MimeMsiLock);
  return ERROR_SUCCESS;
}

int WINAPI MsiMessageBoxExW(
  HWND hwnd,
  LPCWSTR text,
  LPCWSTR caption,
  UINT type,
  DWORD reserved,
  WORD language,
  DWORD flags
)
{
  (void)reserved;
  (void)flags;

  HWND owner = hwnd ? hwnd : MimeMsiInterfaceOwner();
  PCWSTR title = caption ? caption : L"Windows Installer";
  return MessageBoxExW(owner, text ? text : L"", title, type, language);
}

int WINAPI MsiMessageBoxW(
  HWND hwnd,
  LPCWSTR text,
  LPCWSTR caption,
  UINT type,
  DWORD reserved,
  WORD language
)
{
  return MsiMessageBoxExW(hwnd, text, caption, type, reserved, language, 0);
}

int WINAPI MsiLoadStringW(
  HINSTANCE instance,
  UINT id,
  LPWSTR buffer,
  int max,
  WORD language
)
{
  if (!buffer || max <= 0) {
    return 0;
  }

  HMODULE mod = instance ? (HMODULE)instance : MimeMsiModule;
  HRSRC res = FindResourceExW(
    mod,
    MAKEINTRESOURCEW(6),
    MAKEINTRESOURCEW((id >> 4) + 1),
    language
  );

  if (!res && language) {
    res = FindResourceExW(
      mod,
      MAKEINTRESOURCEW(6),
      MAKEINTRESOURCEW((id >> 4) + 1),
      0
    );
  }

  if (!res) {
    return LoadStringW(mod, id, buffer, max);
  }

  HGLOBAL loaded = LoadResource(mod, res);
  const WORD *data = loaded ? LockResource(loaded) : nullptr;
  DWORD bytes = SizeofResource(mod, res);

  if (!data || bytes < sizeof(WORD)) {
    buffer[0] = 0;
    return 0;
  }

  const WORD *end = data + bytes / sizeof(WORD);
  UINT index = id & 15;
  const WORD *ptr = data;

  for (UINT i = 0; i < index; i++) {
    if (ptr >= end) {
      buffer[0] = 0;
      return 0;
    }

    WORD len = *ptr++;
    if (ptr + len > end) {
      buffer[0] = 0;
      return 0;
    }

    ptr += len;
  }

  if (ptr >= end) {
    buffer[0] = 0;
    return 0;
  }

  WORD len = *ptr++;
  if (ptr + len > end) {
    buffer[0] = 0;
    return 0;
  }

  int copy = (int)len < max - 1 ? (int)len : max - 1;
  if (copy > 0) {
    memcpy(buffer, ptr, (SIZE_T)copy * sizeof(WCHAR));
  }

  buffer[copy] = 0;
  return copy;
}
