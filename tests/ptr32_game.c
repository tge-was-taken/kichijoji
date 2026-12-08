/* A marked unit shaped like generated game code and data: pointers are 32-bit, data words that hold
   addresses are static initializers, memory is reached through game addresses. */
#include "compiler.h"

typedef unsigned char u8;
typedef unsigned int u32;
typedef __UINTPTR_TYPE__ uptr;

#define GAME_MEM(T, addr) (*(T *)(uptr)(u32)(addr))

struct Node {
    u32 value;
    struct Node *next;
    void (*visit)(struct Node *node);
};

static void visitNode(struct Node *node) { node->value += 10; }

/* A segment block: bytes and pointer words in the PS1 layout, with a label inside it. */
struct Block {
    u8 head[8];
    struct Node tail;
    struct Node first;
    u32 *money;
};

SMT_GAME_DATA struct Block gameBlock = {
    {1, 2, 3, 4, 5, 6, 7, 8},
    {2, 0, visitNode},
    {1, &gameBlock.tail, visitNode},
    (u32 *)&gameBlock.head[4],
};
__asm__(".globl gameFirst\n.set gameFirst, gameBlock+20");

/* Outside smt_data, so ASan gives it redzones. */
u32 gameWords[4];

u32 getNodeSize(void) { return sizeof(struct Node); }
u32 getBlockSize(void) { return sizeof(struct Block); }
u32 getBlockAddress(void) { return (u32)(uptr)&gameBlock; }
u32 getVisitAddress(void) { return (u32)(uptr)visitNode; }
u32 getWordsAddress(void) { return (u32)(uptr)gameWords; }

/* Visits the list from gameFirst through the 32-bit links and function pointers, returns the sum. */
u32 visitNodes(void)
{
    extern struct Node gameFirst;
    u32 sum = 0;
    for (struct Node *node = &gameFirst; node; node = node->next) {
        node->visit(node);
        sum += node->value;
    }
    return sum;
}

u32 readWord(u32 address) { return GAME_MEM(u32, address); }
void writeWord(u32 address, u32 value) { GAME_MEM(u32, address) = value; }

/* Stores a host stack address in a 32-bit pointer, which the narrowing check refuses. */
u32 narrowLocal(void)
{
    static u32 *volatile kept;
    u32 local = 1;
    kept = &local;
    return *kept;
}
