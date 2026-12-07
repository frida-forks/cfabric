#ifndef CF_CHECKED_IR_H
#define CF_CHECKED_IR_H

#include "cfabric_ir.h"

#define CF_CHECKED_MAX_BLOCKS 256
#define CF_CHECKED_PLACE_WORDS ((MAX_LOCALS + 63) / 64)

typedef struct {
    uint32_t line, column;
} CfCheckedSpan;

typedef enum {
    CF_CHECKED_BOOL,
    CF_CHECKED_I64,
} CfCheckedType;

typedef struct {
    CfStr name;
    CfCheckedType type;
} CfCheckedPlace;

typedef enum {
    CF_CHECKED_CONST,
    CF_CHECKED_COPY,
    CF_CHECKED_MOVE, /* Transfer a whole place and make the source unavailable. */
} CfCheckedOpcode;

typedef struct {
    CfCheckedSpan span;
    CfCheckedOpcode opcode;
    uint16_t dest;
    union {
        int64_t constant;
        uint16_t source;
    } value;
} CfCheckedOp;

typedef enum {
    CF_CHECKED_GOTO,
    CF_CHECKED_BRANCH,
    CF_CHECKED_RETURN,
} CfCheckedTermKind;

typedef struct {
    CfCheckedSpan span;
    CfCheckedTermKind kind;
    uint16_t value; /* Condition or return place. */
    uint16_t target, otherwise;
} CfCheckedTerm;

typedef struct {
    uint32_t first_op, op_count;
    CfCheckedTerm term;
} CfCheckedBlock;

typedef struct {
    const char *name;
    const CfCheckedPlace *places; /* Parameters occupy the first places. */
    const CfCheckedBlock *blocks; /* Block zero is the entry. */
    const CfCheckedOp *ops;
    uint16_t place_count, param_count, block_count;
    uint32_t op_count;
    CfCheckedType result;
} CfCheckedFunction;

typedef struct {
    uint64_t initialized[CF_CHECKED_MAX_BLOCKS][CF_CHECKED_PLACE_WORDS];
    uint16_t pending[CF_CHECKED_MAX_BLOCKS];
    uint8_t status[CF_CHECKED_MAX_BLOCKS];
} CfCheckedScratch;

typedef struct {
    CfCheckedSpan span;
    const char *message;
    CfStr place;
    CfCheckedSpan move_span;
} CfCheckedError;

bool cf_checked_verify(const CfCheckedFunction *fn, CfCheckedScratch *scratch, CfCheckedError *error);
/* Verify before appending a function to the current netlist. */
bool cf_checked_lower(const CfCheckedFunction *fn, CfCheckedScratch *scratch, CfCheckedError *error);

#endif
