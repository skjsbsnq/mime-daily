#include "tm.h"

static const GUID *guid_of(const KTMOBJECT_NAMESPACE *ns, const TM_LINKS *links)
{
    return (const GUID *)((const UCHAR *)links - ns->LinksOffset + ns->GuidOffset);
}

static PVOID object_of(const KTMOBJECT_NAMESPACE *ns, const TM_LINKS *links)
{
    return (UCHAR *)links - ns->LinksOffset;
}

static KTMOBJECT_NAMESPACE_LINK *link_of(const KTMOBJECT_NAMESPACE *ns, PVOID object)
{
    return (KTMOBJECT_NAMESPACE_LINK *)((UCHAR *)object + ns->LinksOffset);
}

/* TmpNamespaceCompareGuids of tm.sys 26300 orders the identifiers as bytes. */
static int compare(const GUID *a, const GUID *b)
{
    return memcmp(a, b, sizeof(GUID));
}

static void replace_child(TM_LINKS *parent, TM_LINKS *old, TM_LINKS *new)
{
    if (parent->LeftChild == old)
        parent->LeftChild = new;
    else
        parent->RightChild = new;
    if (new)
        new->Parent = parent;
}

/* the balance of a node is the height of its right subtree less that of its left. */
static TM_LINKS *rotate_left(TM_LINKS *x)
{
    TM_LINKS *y = x->RightChild;
    replace_child(x->Parent, x, y);
    x->RightChild = y->LeftChild;
    if (x->RightChild)
        x->RightChild->Parent = x;
    y->LeftChild = x;
    x->Parent = y;
    x->Balance = (CHAR)(x->Balance - 1 - (y->Balance > 0 ? y->Balance : 0));
    y->Balance = (CHAR)(y->Balance - 1 + (x->Balance < 0 ? x->Balance : 0));
    return y;
}

static TM_LINKS *rotate_right(TM_LINKS *x)
{
    TM_LINKS *y = x->LeftChild;
    replace_child(x->Parent, x, y);
    x->LeftChild = y->RightChild;
    if (x->LeftChild)
        x->LeftChild->Parent = x;
    y->RightChild = x;
    x->Parent = y;
    x->Balance = (CHAR)(x->Balance + 1 - (y->Balance < 0 ? y->Balance : 0));
    y->Balance = (CHAR)(y->Balance + 1 + (x->Balance > 0 ? x->Balance : 0));
    return y;
}

/* a node two levels out of balance, put right by one rotation or two. returns the root of the subtree. */
static TM_LINKS *rebalance(TM_LINKS *node)
{
    if (node->Balance > 0) {
        if (node->RightChild->Balance < 0)
            rotate_right(node->RightChild);
        return rotate_left(node);
    }
    if (node->LeftChild->Balance > 0)
        rotate_left(node->LeftChild);
    return rotate_right(node);
}

static TM_LINKS *find(const KTMOBJECT_NAMESPACE *ns, const GUID *guid)
{
    TM_LINKS *node = ns->BalancedRoot.RightChild;
    while (node) {
        int order = compare(guid, guid_of(ns, node));
        if (!order)
            return node;
        node = order < 0 ? node->LeftChild : node->RightChild;
    }
    return nullptr;
}

static BOOLEAN insert(KTMOBJECT_NAMESPACE *ns, TM_LINKS *links)
{
    TM_LINKS *parent = &ns->BalancedRoot, **slot = &ns->BalancedRoot.RightChild;
    const GUID *guid = guid_of(ns, links);
    while (*slot) {
        parent = *slot;
        int order = compare(guid, guid_of(ns, parent));
        if (!order)
            return FALSE;
        slot = order < 0 ? &parent->LeftChild : &parent->RightChild;
    }
    links->LeftChild = links->RightChild = nullptr;
    links->Balance = 0;
    links->Parent = parent;
    *slot = links;
    ns->NumberOfElements++;
    for (TM_LINKS *child = links; parent != &ns->BalancedRoot; child = parent, parent = parent->Parent) {
        parent->Balance = (CHAR)(parent->Balance + (parent->LeftChild == child ? -1 : 1));
        if (!parent->Balance)
            break;
        if (parent->Balance == 2 || parent->Balance == -2) {
            rebalance(parent);
            break;
        }
    }
    return TRUE;
}

/* the successor takes the place of a node with two children, which leaves the node at most one. */
static void swap_with_successor(TM_LINKS *node, TM_LINKS *next)
{
    TM_LINKS *next_parent = next->Parent, *next_right = next->RightChild, *right = node->RightChild;
    CCHAR balance = node->Balance;
    replace_child(node->Parent, node, next);
    next->LeftChild = node->LeftChild;
    next->LeftChild->Parent = next;
    if (next_parent == node) {
        next->RightChild = node;
        node->Parent = next;
    } else {
        next->RightChild = right;
        right->Parent = next;
        next_parent->LeftChild = node;
        node->Parent = next_parent;
    }
    node->LeftChild = nullptr;
    node->RightChild = next_right;
    if (next_right)
        next_right->Parent = node;
    node->Balance = next->Balance;
    next->Balance = balance;
}

static void detach(KTMOBJECT_NAMESPACE *ns, TM_LINKS *links)
{
    if (links->LeftChild && links->RightChild) {
        TM_LINKS *next = links->RightChild;
        while (next->LeftChild)
            next = next->LeftChild;
        swap_with_successor(links, next);
    }
    TM_LINKS *parent = links->Parent;
    TM_LINKS *child = links->LeftChild ? links->LeftChild : links->RightChild;
    BOOLEAN left = parent->LeftChild == links;
    replace_child(parent, links, child);
    ns->NumberOfElements--;
    while (parent != &ns->BalancedRoot) {
        parent->Balance = (CHAR)(parent->Balance + (left ? 1 : -1));
        if (parent->Balance == 1 || parent->Balance == -1)
            break;
        if (parent->Balance) {
            parent = rebalance(parent);
            if (parent->Balance)
                break;
        }
        left = parent->Parent->LeftChild == parent;
        parent = parent->Parent;
    }
    links->Parent = links->LeftChild = links->RightChild = nullptr;
    links->Balance = 0;
}

static TM_LINKS *first(const KTMOBJECT_NAMESPACE *ns)
{
    TM_LINKS *node = ns->BalancedRoot.RightChild;
    while (node && node->LeftChild)
        node = node->LeftChild;
    return node;
}

static TM_LINKS *next_of(const KTMOBJECT_NAMESPACE *ns, TM_LINKS *node)
{
    if (node->RightChild) {
        node = node->RightChild;
        while (node->LeftChild)
            node = node->LeftChild;
        return node;
    }
    while (node->Parent != &ns->BalancedRoot && node->Parent->RightChild == node)
        node = node->Parent;
    return node->Parent == &ns->BalancedRoot ? nullptr : node->Parent;
}

/* the first node whose identifier comes after the given one. */
static TM_LINKS *first_after(const KTMOBJECT_NAMESPACE *ns, const GUID *guid)
{
    TM_LINKS *node = ns->BalancedRoot.RightChild, *best = nullptr;
    while (node) {
        if (compare(guid, guid_of(ns, node)) < 0) {
            best = node;
            node = node->LeftChild;
        } else {
            node = node->RightChild;
        }
    }
    return best;
}

void TmpNamespaceInitialize(KTMOBJECT_NAMESPACE *ns, USHORT links_offset, USHORT guid_offset)
{
    memset(ns, 0, sizeof(*ns));
    ns->LinksOffset = links_offset;
    ns->GuidOffset = guid_offset;
    KeInitializeMutex(&ns->Mutex, 0);
}

BOOLEAN TmpNamespaceIsLinked(const KTMOBJECT_NAMESPACE_LINK *link)
{
    return link->Links.Parent != nullptr;
}

/* the owner, when there is one, is referenced for as long as the object is in its namespace. */
NTSTATUS TmpNamespaceInsert(KTMOBJECT_NAMESPACE *ns, PVOID owner, PVOID object)
{
    if (owner)
        ObReferenceObject(owner);
    TmpLock(&ns->Mutex);
    NTSTATUS status = STATUS_SUCCESS;
    if (ns->Expired)
        status = __atomic_load_n(&TmpShutdownOccurred, __ATOMIC_ACQUIRE) ? STATUS_SYSTEM_SHUTDOWN
                                                                        : STATUS_TRANSACTION_OBJECT_EXPIRED_;
    else if (!insert(ns, &link_of(ns, object)->Links))
        status = STATUS_OBJECT_NAME_COLLISION;
    TmpUnlock(&ns->Mutex);
    if (!NT_SUCCESS(status) && owner)
        ObDereferenceObject(owner);
    return status;
}

void TmpNamespaceRemove(KTMOBJECT_NAMESPACE *ns, PVOID owner, PVOID object)
{
    KTMOBJECT_NAMESPACE_LINK *link = link_of(ns, object);
    TmpLock(&ns->Mutex);
    BOOLEAN linked = TmpNamespaceIsLinked(link);
    if (linked)
        detach(ns, &link->Links);
    TmpUnlock(&ns->Mutex);
    if (owner && linked)
        ObDereferenceObject(owner);
}

/* an object by its identifier, referenced. one whose link expired is as good as gone. */
NTSTATUS TmpNamespaceLookup(KTMOBJECT_NAMESPACE *ns, const GUID *guid, PVOID *object)
{
    NTSTATUS status;
    *object = nullptr;
    TmpLock(&ns->Mutex);
    if (ns->Expired) {
        status = STATUS_INVALID_HANDLE;
    } else {
        TM_LINKS *links = find(ns, guid);
        if (!links || ((KTMOBJECT_NAMESPACE_LINK *)links)->Expired) {
            status = STATUS_OBJECT_NAME_NOT_FOUND;
        } else {
            *object = object_of(ns, links);
            status = ObReferenceObjectSafe(*object) ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
            if (!NT_SUCCESS(status))
                *object = nullptr;
        }
    }
    TmpUnlock(&ns->Mutex);
    return status;
}

NTSTATUS TmpNamespaceRename(KTMOBJECT_NAMESPACE *ns, PVOID object, const GUID *guid)
{
    KTMOBJECT_NAMESPACE_LINK *link = link_of(ns, object);
    GUID *own = (GUID *)((UCHAR *)object + ns->GuidOffset);
    TmpLock(&ns->Mutex);
    NTSTATUS status = STATUS_SUCCESS;
    if (!TmpNamespaceIsLinked(link) || link->Expired) {
        *own = *guid;
    } else {
        GUID old = *own;
        detach(ns, &link->Links);
        *own = *guid;
        if (!insert(ns, &link->Links)) {
            *own = old;
            insert(ns, &link->Links);
            status = STATUS_OBJECT_NAME_COLLISION;
        }
    }
    TmpUnlock(&ns->Mutex);
    return status;
}

void TmpNamespaceExpire(KTMOBJECT_NAMESPACE *ns)
{
    TmpLock(&ns->Mutex);
    ns->Expired = TRUE;
    TmpUnlock(&ns->Mutex);
}

void TmpNamespaceActivate(KTMOBJECT_NAMESPACE *ns)
{
    TmpLock(&ns->Mutex);
    ns->Expired = FALSE;
    TmpUnlock(&ns->Mutex);
}

BOOLEAN TmpNamespaceIsEmpty(KTMOBJECT_NAMESPACE *ns)
{
    return !ns->NumberOfElements;
}

/*
 * every object whose link has not expired, in the order of the identifiers. the routine may take the object out of
 * the namespace, so the walk goes on from its identifier and not from its links. the last status is returned.
 */
NTSTATUS TmpNamespaceForEach(KTMOBJECT_NAMESPACE *ns, TM_NAMESPACE_ROUTINE routine, PVOID context)
{
    NTSTATUS status = STATUS_SUCCESS;
    TmpLock(&ns->Mutex);
    for (TM_LINKS *links = first(ns); links;) {
        GUID guid = *guid_of(ns, links);
        if (!((KTMOBJECT_NAMESPACE_LINK *)links)->Expired) {
            PVOID object = object_of(ns, links);
            if (ObReferenceObjectSafe(object)) {
                TmpUnlock(&ns->Mutex);
                status = routine(object, context);
                ObDereferenceObject(object);
                TmpLock(&ns->Mutex);
            }
        }
        links = first_after(ns, &guid);
    }
    TmpUnlock(&ns->Mutex);
    return status;
}

/* TmpNamespaceEnumerate of tm.sys 26300: the identifiers after a given one, as many as fit. */
NTSTATUS TmpNamespaceEnumerate(KTMOBJECT_NAMESPACE *ns, const GUID *after, GUID *ids, ULONG capacity, ULONG *count)
{
    *count = 0;
    TmpLock(&ns->Mutex);
    for (TM_LINKS *links = first_after(ns, after); links && *count < capacity; links = next_of(ns, links))
        if (!((KTMOBJECT_NAMESPACE_LINK *)links)->Expired)
            ids[(*count)++] = *guid_of(ns, links);
    TmpUnlock(&ns->Mutex);
    return *count < capacity ? STATUS_NO_MORE_ENTRIES : STATUS_SUCCESS;
}
