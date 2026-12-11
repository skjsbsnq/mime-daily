#include "../ntos.h"
#include <mime/rtltables.h>

/* splay trees of RTL_SPLAY_LINKS, whose root is its own parent, and the generic tables built on them. */

#define FAST_FAIL_CORRUPT_LIST_ENTRY 3

/* a generic table entry: the splay links, the insert order list entry, then the user data. */
typedef struct _TABLE_ENTRY_HEADER {
    RTL_SPLAY_LINKS Links;
    LIST_ENTRY ListEntry;
} TABLE_ENTRY_HEADER, *PTABLE_ENTRY_HEADER;

static PVOID entry_data(PRTL_SPLAY_LINKS links)
{
    return (PUCHAR)links + sizeof(TABLE_ENTRY_HEADER);
}

/* puts links where grand stood below its parent, or makes it the root. */
static void take_place(PRTL_SPLAY_LINKS grand, PRTL_SPLAY_LINKS links)
{
    PRTL_SPLAY_LINKS above = grand->Parent;
    if (above == grand) {
        links->Parent = links;
        return;
    }
    links->Parent = above;
    if (above->LeftChild == grand)
        above->LeftChild = links;
    else
        above->RightChild = links;
}

static void set_left(PRTL_SPLAY_LINKS node, PRTL_SPLAY_LINKS child)
{
    node->LeftChild = child;
    if (child)
        child->Parent = node;
}

static void set_right(PRTL_SPLAY_LINKS node, PRTL_SPLAY_LINKS child)
{
    node->RightChild = child;
    if (child)
        child->Parent = node;
}

PRTL_SPLAY_LINKS NTAPI RtlSplay(PRTL_SPLAY_LINKS links)
{
    while (links->Parent != links) {
        PRTL_SPLAY_LINKS parent = links->Parent, grand = parent->Parent;
        if (parent->LeftChild == links) {
            if (grand == parent) {
                set_left(parent, links->RightChild);
                links->RightChild = parent;
                parent->Parent = links;
                links->Parent = links;
            } else if (grand->LeftChild == parent) {
                set_left(parent, links->RightChild);
                set_left(grand, parent->RightChild);
                take_place(grand, links);
                set_right(links, parent);
                set_right(parent, grand);
            } else {
                set_right(grand, links->LeftChild);
                set_left(parent, links->RightChild);
                take_place(grand, links);
                set_left(links, grand);
                set_right(links, parent);
            }
        } else {
            if (grand == parent) {
                set_right(parent, links->LeftChild);
                links->LeftChild = parent;
                parent->Parent = links;
                links->Parent = links;
            } else if (grand->RightChild == parent) {
                set_right(grand, parent->LeftChild);
                set_right(parent, links->LeftChild);
                take_place(grand, links);
                set_left(links, parent);
                set_left(parent, grand);
            } else {
                set_right(parent, links->LeftChild);
                set_left(grand, links->RightChild);
                take_place(grand, links);
                set_left(links, parent);
                set_right(links, grand);
            }
        }
    }
    return links;
}

PRTL_SPLAY_LINKS NTAPI RtlSubtreeSuccessor(PRTL_SPLAY_LINKS links)
{
    PRTL_SPLAY_LINKS node = links->RightChild;
    if (node)
        while (node->LeftChild)
            node = node->LeftChild;
    return node;
}

PRTL_SPLAY_LINKS NTAPI RtlSubtreePredecessor(PRTL_SPLAY_LINKS links)
{
    PRTL_SPLAY_LINKS node = links->LeftChild;
    if (node)
        while (node->RightChild)
            node = node->RightChild;
    return node;
}

PRTL_SPLAY_LINKS NTAPI RtlRealSuccessor(PRTL_SPLAY_LINKS links)
{
    if (links->RightChild)
        return RtlSubtreeSuccessor(links);
    PRTL_SPLAY_LINKS child = links, node = links->Parent;
    while (node->RightChild == child) {
        child = node;
        node = node->Parent;
    }
    return node->LeftChild == child ? node : nullptr;
}

PRTL_SPLAY_LINKS NTAPI RtlRealPredecessor(PRTL_SPLAY_LINKS links)
{
    if (links->LeftChild)
        return RtlSubtreePredecessor(links);
    PRTL_SPLAY_LINKS child = links, node = links->Parent;
    while (node->LeftChild == child) {
        child = node;
        node = node->Parent;
    }
    return node->RightChild == child ? node : nullptr;
}

static PRTL_SPLAY_LINKS swapped(PRTL_SPLAY_LINKS node, PRTL_SPLAY_LINKS a, PRTL_SPLAY_LINKS b)
{
    return node == a ? b : node == b ? a : node;
}

/* exchanges the places of two nodes in the tree, whether or not one is the parent of the other. */
static void swap_splay_links(PRTL_SPLAY_LINKS a, PRTL_SPLAY_LINKS b)
{
    PRTL_SPLAY_LINKS a_parent = a->Parent, a_left = a->LeftChild, a_right = a->RightChild;
    PRTL_SPLAY_LINKS b_parent = b->Parent, b_left = b->LeftChild, b_right = b->RightChild;
    PRTL_SPLAY_LINKS *a_slot = nullptr, *b_slot = nullptr;
    if (a_parent != a && a_parent != b)
        a_slot = a_parent->LeftChild == a ? &a_parent->LeftChild : &a_parent->RightChild;
    if (b_parent != b && b_parent != a)
        b_slot = b_parent->LeftChild == b ? &b_parent->LeftChild : &b_parent->RightChild;

    a->Parent = b_parent == b ? a : swapped(b_parent, a, b);
    a->LeftChild = swapped(b_left, a, b);
    a->RightChild = swapped(b_right, a, b);
    b->Parent = a_parent == a ? b : swapped(a_parent, a, b);
    b->LeftChild = swapped(a_left, a, b);
    b->RightChild = swapped(a_right, a, b);
    if (a_slot)
        *a_slot = b;
    if (b_slot)
        *b_slot = a;
    if (a->LeftChild && a->LeftChild != b)
        a->LeftChild->Parent = a;
    if (a->RightChild && a->RightChild != b)
        a->RightChild->Parent = a;
    if (b->LeftChild && b->LeftChild != a)
        b->LeftChild->Parent = b;
    if (b->RightChild && b->RightChild != a)
        b->RightChild->Parent = b;
}

/* a node with two children first trades places with its predecessor, so it leaves with at most one. */
PRTL_SPLAY_LINKS NTAPI RtlDelete(PRTL_SPLAY_LINKS links)
{
    if (links->LeftChild && links->RightChild)
        swap_splay_links(RtlSubtreePredecessor(links), links);
    PRTL_SPLAY_LINKS child = links->LeftChild ? links->LeftChild : links->RightChild;
    PRTL_SPLAY_LINKS parent = links->Parent;
    if (parent == links) {
        if (child)
            child->Parent = child;
        return child;
    }
    if (parent->LeftChild == links)
        parent->LeftChild = child;
    else
        parent->RightChild = child;
    if (child)
        child->Parent = parent;
    return RtlSplay(parent);
}

void NTAPI RtlDeleteNoSplay(PRTL_SPLAY_LINKS links, PRTL_SPLAY_LINKS *root)
{
    if (links->LeftChild && links->RightChild) {
        PRTL_SPLAY_LINKS predecessor = RtlSubtreePredecessor(links);
        if (links->Parent == links)
            *root = predecessor;
        swap_splay_links(predecessor, links);
    }
    PRTL_SPLAY_LINKS child = links->LeftChild ? links->LeftChild : links->RightChild;
    PRTL_SPLAY_LINKS parent = links->Parent;
    if (parent == links) {
        if (child)
            child->Parent = child;
        *root = child;
        return;
    }
    if (parent->LeftChild == links)
        parent->LeftChild = child;
    else
        parent->RightChild = child;
    if (child)
        child->Parent = parent;
}

void NTAPI RtlInitializeGenericTable(PRTL_GENERIC_TABLE table, PRTL_GENERIC_COMPARE_ROUTINE compare,
                                     PRTL_GENERIC_ALLOCATE_ROUTINE allocate, PRTL_GENERIC_FREE_ROUTINE free_routine,
                                     PVOID context)
{
    table->TableRoot = nullptr;
    InitializeListHead(&table->InsertOrderList);
    table->OrderedPointer = &table->InsertOrderList;
    table->WhichOrderedElement = 0;
    table->NumberGenericTableElements = 0;
    table->CompareRoutine = compare;
    table->AllocateRoutine = allocate;
    table->FreeRoutine = free_routine;
    table->TableContext = context;
}

static TABLE_SEARCH_RESULT find_node_or_parent(PRTL_GENERIC_TABLE table, PVOID buffer, PRTL_SPLAY_LINKS *found)
{
    PRTL_SPLAY_LINKS node = table->TableRoot;
    if (!node)
        return TableEmptyTree;
    for (;;) {
        RTL_GENERIC_COMPARE_RESULTS result = table->CompareRoutine(table, buffer, entry_data(node));
        if (result == GenericLessThan) {
            if (!node->LeftChild) {
                *found = node;
                return TableInsertAsLeft;
            }
            node = node->LeftChild;
        } else if (result == GenericGreaterThan) {
            if (!node->RightChild) {
                *found = node;
                return TableInsertAsRight;
            }
            node = node->RightChild;
        } else {
            *found = node;
            return TableFoundNode;
        }
    }
}

PVOID NTAPI RtlInsertElementGenericTableFull(PRTL_GENERIC_TABLE table, PVOID buffer, ULONG size, PBOOLEAN new_element,
                                             PVOID node_or_parent, TABLE_SEARCH_RESULT result)
{
    PRTL_SPLAY_LINKS node = node_or_parent;
    if (result != TableFoundNode) {
        ULONG total = size + sizeof(TABLE_ENTRY_HEADER);
        PTABLE_ENTRY_HEADER entry = total >= size ? table->AllocateRoutine(table, total) : nullptr;
        if (!entry) {
            if (new_element)
                *new_element = FALSE;
            return nullptr;
        }
        entry->Links.Parent = &entry->Links;
        entry->Links.LeftChild = nullptr;
        entry->Links.RightChild = nullptr;
        PLIST_ENTRY tail = table->InsertOrderList.Blink;
        if (tail->Flink != &table->InsertOrderList)
            __fastfail(FAST_FAIL_CORRUPT_LIST_ENTRY);
        InsertTailList(&table->InsertOrderList, &entry->ListEntry);
        table->NumberGenericTableElements++;
        if (result == TableEmptyTree) {
            table->TableRoot = &entry->Links;
        } else {
            if (result == TableInsertAsLeft)
                node->LeftChild = &entry->Links;
            else
                node->RightChild = &entry->Links;
            entry->Links.Parent = node;
        }
        memmove(entry + 1, buffer, size);
        node = &entry->Links;
    }
    table->TableRoot = RtlSplay(node);
    if (new_element)
        *new_element = result != TableFoundNode;
    return entry_data(node);
}

PVOID NTAPI RtlInsertElementGenericTable(PRTL_GENERIC_TABLE table, PVOID buffer, ULONG size, PBOOLEAN new_element)
{
    PRTL_SPLAY_LINKS node = nullptr;
    TABLE_SEARCH_RESULT result = find_node_or_parent(table, buffer, &node);
    return RtlInsertElementGenericTableFull(table, buffer, size, new_element, node, result);
}

PVOID NTAPI RtlLookupElementGenericTableFull(PRTL_GENERIC_TABLE table, PVOID buffer, PVOID *node_or_parent,
                                             TABLE_SEARCH_RESULT *search_result)
{
    PRTL_SPLAY_LINKS node;
    TABLE_SEARCH_RESULT result = find_node_or_parent(table, buffer, &node);
    *search_result = result;
    if (result == TableEmptyTree)
        return nullptr;
    *node_or_parent = node;
    if (result != TableFoundNode)
        return nullptr;
    table->TableRoot = RtlSplay(node);
    return entry_data(node);
}

PVOID NTAPI RtlLookupElementGenericTable(PRTL_GENERIC_TABLE table, PVOID buffer)
{
    PRTL_SPLAY_LINKS node;
    if (find_node_or_parent(table, buffer, &node) != TableFoundNode)
        return nullptr;
    table->TableRoot = RtlSplay(node);
    return entry_data(node);
}

BOOLEAN NTAPI RtlDeleteElementGenericTable(PRTL_GENERIC_TABLE table, PVOID buffer)
{
    PRTL_SPLAY_LINKS node;
    if (find_node_or_parent(table, buffer, &node) != TableFoundNode)
        return FALSE;
    table->TableRoot = RtlDelete(node);
    PLIST_ENTRY entry = &((PTABLE_ENTRY_HEADER)node)->ListEntry;
    if (entry->Flink->Blink != entry || entry->Blink->Flink != entry)
        __fastfail(FAST_FAIL_CORRUPT_LIST_ENTRY);
    RemoveEntryList(entry);
    table->NumberGenericTableElements--;
    table->WhichOrderedElement = 0;
    table->OrderedPointer = &table->InsertOrderList;
    table->FreeRoutine(table, node);
    return TRUE;
}

/* the entry returned last was splayed to the root, so the next one is the root's successor. */
PVOID NTAPI RtlEnumerateGenericTable(PRTL_GENERIC_TABLE table, BOOLEAN restart)
{
    PRTL_SPLAY_LINKS node = table->TableRoot;
    if (!node)
        return nullptr;
    if (restart) {
        while (node->LeftChild)
            node = node->LeftChild;
    } else {
        node = RtlRealSuccessor(node);
        if (!node)
            return nullptr;
    }
    table->TableRoot = RtlSplay(node);
    return entry_data(node);
}

/* elements by insert order, walked from the cached position, the head or the tail, whichever is nearest. */
PVOID NTAPI RtlGetElementGenericTable(PRTL_GENERIC_TABLE table, ULONG index)
{
    ULONG which = table->WhichOrderedElement, wanted = index + 1;
    PLIST_ENTRY entry = table->OrderedPointer;
    if (!wanted || wanted > table->NumberGenericTableElements)
        return nullptr;
    if (wanted != which) {
        if (wanted < which) {
            if (wanted > which / 2) {
                for (ULONG steps = which - wanted; steps; steps--)
                    entry = entry->Blink;
            } else {
                entry = &table->InsertOrderList;
                for (ULONG steps = wanted; steps; steps--)
                    entry = entry->Flink;
            }
        } else {
            ULONG forward = wanted - which, backward = table->NumberGenericTableElements - wanted + 1;
            if (forward > backward) {
                entry = &table->InsertOrderList;
                for (; backward; backward--)
                    entry = entry->Blink;
            } else {
                for (; forward; forward--)
                    entry = entry->Flink;
            }
        }
        table->OrderedPointer = entry;
        table->WhichOrderedElement = wanted;
    }
    return entry + 1;
}

ULONG NTAPI RtlNumberGenericTableElements(PRTL_GENERIC_TABLE table)
{
    return table->NumberGenericTableElements;
}

BOOLEAN NTAPI RtlIsGenericTableEmpty(PRTL_GENERIC_TABLE table)
{
    return table->TableRoot == nullptr;
}
