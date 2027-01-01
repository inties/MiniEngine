#ifndef MINIENGINE_INDIRECT_DRAW_LAYOUT_H
#define MINIENGINE_INDIRECT_DRAW_LAYOUT_H

#define INDIRECT_DRAW_VISIBLE_BASE_WORD 0u
#define INDIRECT_DRAW_VERTEX_VIEW_WORD 1u
#define INDIRECT_DRAW_INDEX_VIEW_WORD 5u
#define INDIRECT_DRAW_ARGUMENTS_WORD 9u
#define INDIRECT_DRAW_INSTANCE_COUNT_WORD (INDIRECT_DRAW_ARGUMENTS_WORD + 1u)
#define INDIRECT_DRAW_WORD_COUNT 14u
#define INDIRECT_DRAW_BYTE_STRIDE (INDIRECT_DRAW_WORD_COUNT * 4u)

#ifdef __cplusplus
#include <d3d12.h>
#include <cstddef>
#include <cstdint>

struct DrawItem
{
    uint32_t groupID;
    uint32_t batchID;
};

struct BinRange
{
    uint32_t firstCommand;
    uint32_t capacity;
};

struct IndirectDrawCommand
{
    uint32_t words[INDIRECT_DRAW_WORD_COUNT];
};

static_assert(sizeof(DrawItem) == 8, "DrawItem must be 8 bytes");
static_assert(offsetof(DrawItem, groupID) == 0, "DrawItem::groupID offset mismatch");
static_assert(offsetof(DrawItem, batchID) == 4, "DrawItem::batchID offset mismatch");

static_assert(sizeof(BinRange) == 8, "BinRange must be 8 bytes");
static_assert(offsetof(BinRange, firstCommand) == 0, "BinRange::firstCommand offset mismatch");
static_assert(offsetof(BinRange, capacity) == 4, "BinRange::capacity offset mismatch");

static_assert(sizeof(UINT) == 4, "D3D12 UINT must be 4 bytes");
static_assert(sizeof(D3D12_VERTEX_BUFFER_VIEW) == 16, "D3D12_VERTEX_BUFFER_VIEW must be 16 bytes");
static_assert(sizeof(D3D12_INDEX_BUFFER_VIEW) == 16, "D3D12_INDEX_BUFFER_VIEW must be 16 bytes");
static_assert(sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) == 20, "D3D12_DRAW_INDEXED_ARGUMENTS must be 20 bytes");
static_assert(offsetof(D3D12_DRAW_INDEXED_ARGUMENTS, InstanceCount) == 4, "InstanceCount must be word 10");
static_assert(sizeof(IndirectDrawCommand) == INDIRECT_DRAW_BYTE_STRIDE, "Invalid indirect command stride");

static_assert(INDIRECT_DRAW_VISIBLE_BASE_WORD * 4u == 0, "Invalid indirect constant offset");
static_assert(INDIRECT_DRAW_VERTEX_VIEW_WORD * 4u == 4, "Invalid indirect VBV offset");
static_assert(INDIRECT_DRAW_INDEX_VIEW_WORD * 4u == 20, "Invalid indirect IBV offset");
static_assert(INDIRECT_DRAW_ARGUMENTS_WORD * 4u == 36, "Invalid indirect draw offset");
static_assert(INDIRECT_DRAW_INSTANCE_COUNT_WORD * 4u == 40, "Invalid indirect instance count offset");
static_assert(INDIRECT_DRAW_VERTEX_VIEW_WORD * 4u + sizeof(D3D12_VERTEX_BUFFER_VIEW) ==
    INDIRECT_DRAW_INDEX_VIEW_WORD * 4u, "Invalid indirect VBV layout");
static_assert(INDIRECT_DRAW_INDEX_VIEW_WORD * 4u + sizeof(D3D12_INDEX_BUFFER_VIEW) ==
    INDIRECT_DRAW_ARGUMENTS_WORD * 4u, "Invalid indirect IBV layout");
static_assert(INDIRECT_DRAW_ARGUMENTS_WORD * 4u + offsetof(D3D12_DRAW_INDEXED_ARGUMENTS, InstanceCount) ==
    INDIRECT_DRAW_INSTANCE_COUNT_WORD * 4u, "Invalid indirect count layout");
static_assert(INDIRECT_DRAW_ARGUMENTS_WORD * 4u + sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) ==
    INDIRECT_DRAW_BYTE_STRIDE, "Invalid indirect draw layout");

#endif
#endif
