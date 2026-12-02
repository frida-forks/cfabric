#ifndef CFABRIC_C_VIRTUAL_DECLS_H
#define CFABRIC_C_VIRTUAL_DECLS_H

#include "cfabric_ir.h"

enum VirtualType {
    VTYPE_LONG_DOUBLE = TY_STRUCT_BASE,
    VTYPE_SIZE,
    VTYPE_SSIZE,
    VTYPE_FILE,
    VTYPE_VA_LIST,
    VTYPE_WCHAR,
    VTYPE_I32,
    VTYPE_U32,
    VTYPE_I64,
    VTYPE_U64,
};

typedef struct {
    uint8_t base;
    uint8_t stars;
} VirtualDeclType;

typedef struct {
    VirtualDeclType result;
    VirtualDeclType params[6];
    uint8_t name_token;
    uint8_t token_count;
    uint8_t num_params;
    bool variadic;
} VirtualPrototype;

typedef struct {
    uint16_t offset;
    uint16_t kind;
    uint8_t length;
    uint8_t line;
    uint16_t prototype; /* Index plus one, or zero for an ordinary token. */
} VirtualDeclToken;

typedef struct {
    const VirtualDeclToken *tokens;
    const VirtualPrototype *prototypes;
    uint16_t token_count;
    uint16_t lines;
} VirtualDeclBlock;

void cf_pp_emit_decls(CfStr text, const VirtualDeclBlock *block);
bool cf_virtual_signature(const VirtualPrototype *proto, FnSig *sig);

#endif
