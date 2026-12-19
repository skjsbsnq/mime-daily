/* Host check: DXIL small counted compute loops request SPIR-V unrolling. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "dxil/compile.c"

static const MimeAllocator allocator = {.alloc = nullptr};

static uint32_t test_loop(uint32_t kind, uint32_t body_size, uint32_t body_instructions, uint64_t limit,
                          uint32_t cmp_pred, int exit_on_true)
{
    DxType type = {.kind = DT_INT, .width = 32};
    DxValue mvals[2] = {
        {.kind = DV_NULL, .type = 0, .bits = 0},
        {.kind = DV_INT, .type = 0, .bits = limit},
    };
    uint32_t cmp_ops[2] = {3, 1};
    uint32_t inc_ops[2] = {6, 5};
    DxInst insts[2] = {
        {.op = DI_CMP, .sub = cmp_pred, .type = 0, .value = 2, .count = 2, .ops = cmp_ops},
        {.op = DI_BINOP, .sub = DX_BIN_ADD, .type = 0, .value = 3, .count = 2, .ops = inc_ops},
    };
    DxValue fvals[5] = {
        {.kind = DV_INSTRUCTION, .type = 0, .inst = 0},
        {.kind = DV_INSTRUCTION, .type = 0, .inst = 1},
        {.kind = DV_INT, .type = 0, .bits = 0},
        {.kind = DV_INT, .type = 0, .bits = 1},
        {.kind = DV_NULL, .type = 0, .bits = 0},
    };
    DxFunction fn = {.insts = insts, .inst_count = 2, .values = fvals, .value_count = 5};
    DxModule m = {.types = &type, .type_count = 1, .values = mvals, .value_count = 2};

    uint32_t phi_preds[2] = {3, 1};
    uint32_t phi_values[2] = {4, 3};
    CfgPhi phi = {.result = 6, .type = 0, .count = 2, .preds = phi_preds, .values = phi_values};
    uint32_t merge_pred[1] = {3};
    uint32_t exit_succ[2] = {exit_on_true ? 2u : 0u, exit_on_true ? 0u : 2u};
    CfgBlock blocks[4];
    memset(blocks, 0, sizeof(blocks));
    for (int i = 0; i < 4; i++) {
        blocks[i].source = DX_NONE;
        blocks[i].loop = DX_NONE;
        blocks[i].idom = DX_NONE;
        blocks[i].merge = blocks[i].cont = DX_NONE;
    }
    blocks[0].header = HEADER_LOOP;
    blocks[0].merge = 2;
    blocks[0].cont = 1;
    blocks[0].body_size = body_size;
    blocks[0].body_instructions = body_instructions;
    blocks[0].phis = &phi;
    blocks[0].phi_count = 1;
    blocks[1].idom = 3;
    blocks[1].depth = 2;
    blocks[2].pred = merge_pred;
    blocks[2].pred_count = 1;
    blocks[3].term = TERM_COND;
    blocks[3].cond = 2;
    blocks[3].succ = exit_succ;
    blocks[3].succ_count = 2;
    blocks[3].loop = 0;
    blocks[3].idom = 0;
    blocks[3].depth = 1;
    Cfg cfg = {.blocks = blocks, .count = 4, .module = &m, .function = &fn};

    Compiler c;
    memset(&c, 0, sizeof(c));
    c.m = m;
    c.f = &fn;
    c.cfg = &cfg;
    c.kind = kind;
    return loop_control(&c, 0);
}

int main(void)
{
    assert(DXIL_COMPUTE_REVISION == 1u);
    assert(test_loop(KIND_COMPUTE, 3, 3, 4, DX_ICMP_EQ, 1) == SpvLoopControlUnrollMask);
    assert(test_loop(KIND_COMPUTE, 3, 3, 4, DX_ICMP_NE, 0) == SpvLoopControlUnrollMask);
    assert(test_loop(KIND_COMPUTE, 3, 3, 4, DX_ICMP_UGE, 1) == SpvLoopControlUnrollMask);
    assert(test_loop(KIND_PIXEL, 3, 3, 4, DX_ICMP_EQ, 1) == SpvLoopControlMaskNone);
    assert(test_loop(KIND_COMPUTE, 13, 3, 4, DX_ICMP_EQ, 1) == SpvLoopControlMaskNone);
    assert(test_loop(KIND_COMPUTE, 3, 300, 4, DX_ICMP_EQ, 1) == SpvLoopControlMaskNone);
    assert(test_loop(KIND_COMPUTE, 3, 3, 100, DX_ICMP_EQ, 1) == SpvLoopControlMaskNone);
    assert(test_loop(KIND_COMPUTE, 3, 3, 1, DX_ICMP_EQ, 1) == SpvLoopControlMaskNone);
    puts("b1-dxil-loop-host: PASS (small compute loops request unroll, bounds respected)");
    return 0;
}
