#include "checked.h"

#include <string.h>

enum { UNREACHED, QUEUED, PROCESSED };

typedef struct {
    uint64_t owners[CF_CHECKED_PLACE_WORDS];
    uint64_t possible[CF_CHECKED_MAX_BLOCKS][CF_CHECKED_PLACE_WORDS];
    uint64_t conditional[CF_CHECKED_PLACE_WORDS];
    uint16_t flags[MAX_LOCALS];
    bool has_heap;
} CleanupFacts;

typedef struct {
    uint64_t live, ended;
} ReferenceLoans;

typedef struct {
    uint64_t active;
    uint64_t dead_storage[CF_CHECKED_PLACE_WORDS];
    ReferenceLoans references[CF_CHECKED_MAX_REFERENCES];
} BorrowState;

typedef struct {
    BorrowState *inputs;
    BorrowState working;
    const CfCheckedOp *origins[CF_CHECKED_MAX_LOANS];
    uint64_t shared[MAX_LOCALS], exclusive[MAX_LOCALS];
    uint8_t reference_index[MAX_LOCALS], reference_count;
} BorrowFacts;

static bool reject(CfCheckedError *error, CfCheckedSpan span, const char *message, CfStr place) {
    if (error) *error = (CfCheckedError){.span = span, .message = message, .place = place};
    return false;
}

static bool scalar_type(CfCheckedType type) {
    return type == CF_CHECKED_BOOL || type == CF_CHECKED_I64;
}

static bool reference_type(CfCheckedType type) {
    return type >= CF_CHECKED_SHARED_BOOL && type <= CF_CHECKED_EXCLUSIVE_I64;
}

static bool has_two_edges(CfCheckedTermKind kind) {
    return kind == CF_CHECKED_BRANCH || kind == CF_CHECKED_ALLOC;
}

static bool exclusive_reference(CfCheckedType type) {
    return type == CF_CHECKED_EXCLUSIVE_BOOL || type == CF_CHECKED_EXCLUSIVE_I64;
}

static CfCheckedType pointee_type(CfCheckedType type) {
    return type == CF_CHECKED_SHARED_BOOL || type == CF_CHECKED_EXCLUSIVE_BOOL ? CF_CHECKED_BOOL : CF_CHECKED_I64;
}

static void clear_place(uint64_t *facts, uint16_t place) {
    facts[place / 64] &= ~(UINT64_C(1) << (place % 64));
}

static void initialize_place(uint64_t *facts, uint16_t place) {
    facts[place / 64] |= UINT64_C(1) << (place % 64);
}

static bool is_initialized(const uint64_t *facts, uint16_t place) {
    return (facts[place / 64] & (UINT64_C(1) << (place % 64))) != 0;
}

static bool verify_structure(const CfCheckedFunction *fn, CleanupFacts *cleanup, BorrowFacts *borrows,
                             CfCheckedError *error) {
    const CfCheckedSpan no_span = {0};
    const CfStr no_place = {0};
    if (!fn->name || !*fn->name || strlen(fn->name) >= CF_IDENT_SIZE || !scalar_type(fn->result))
        return reject(error, no_span, "invalid function signature", no_place);
    if (fn->block_count > CF_CHECKED_MAX_BLOCKS || fn->place_count > MAX_LOCALS ||
        fn->param_count > MAX_CALL_ARGS || fn->op_count > MAX_NODES / 2 ||
        fn->loan_count > CF_CHECKED_MAX_LOANS)
        return reject(error, no_span, "checked function exceeds IR capacity", no_place);
    if (!fn->block_count || !fn->blocks || fn->param_count > fn->place_count ||
        (fn->place_count && !fn->places) || (fn->op_count && !fn->ops))
        return reject(error, no_span, "invalid function tables", no_place);
    if (cleanup) {
        if (!fn->drop_order || fn->drop_count > fn->place_count)
            return reject(error, no_span, "invalid cleanup order", no_place);
        memset(cleanup->owners, 0, sizeof(cleanup->owners));
        memset(cleanup->conditional, 0, sizeof(cleanup->conditional));
        cleanup->has_heap = false;
        for (uint16_t i = 0; i < fn->drop_count; i++) {
            uint16_t place = fn->drop_order[i];
            if (place >= fn->place_count || is_initialized(cleanup->owners, place))
                return reject(error, no_span, "invalid cleanup order", no_place);
            CfCheckedType type = fn->places[place].type;
            if (!scalar_type(type) && type != CF_CHECKED_OWNED_I64)
                return reject(error, no_span, "invalid cleanup order", no_place);
            cleanup->has_heap |= type == CF_CHECKED_OWNED_I64;
            initialize_place(cleanup->owners, place);
        }
    }
    for (uint16_t p = 0; p < fn->place_count; p++) {
        const CfCheckedPlace *place = &fn->places[p];
        if (scalar_type(place->type)) continue;
        if (place->type == CF_CHECKED_OWNED_I64) {
            if (p < fn->param_count || !cleanup || !is_initialized(cleanup->owners, p))
                return reject(error, no_span, "heap owner must be a local listed for cleanup", place->name);
            continue;
        }
        if (!borrows || !reference_type(place->type))
            return reject(error, no_span, "invalid place type", fn->places[p].name);
        if (p < fn->param_count)
            return reject(error, no_span, "reference parameters are unsupported", place->name);
        if (borrows->reference_count == CF_CHECKED_MAX_REFERENCES)
            return reject(error, no_span, "checked function exceeds reference capacity", place->name);
        borrows->reference_index[p] = borrows->reference_count++;
    }

    uint32_t next_op = 0;
    for (uint16_t b = 0; b < fn->block_count; b++) {
        const CfCheckedBlock *block = &fn->blocks[b];
        const CfCheckedTerm *term = &block->term;
        if (block->first_op != next_op || block->op_count > fn->op_count - next_op)
            return reject(error, term->span, "invalid block operation range", no_place);
        next_op += block->op_count;
        for (uint32_t i = block->first_op; i < next_op; i++) {
            const CfCheckedOp *op = &fn->ops[i];
            if (op->opcode == CF_CHECKED_END_LOAN) {
                if (op->value.loan >= fn->loan_count)
                    return reject(error, op->span, "invalid loan to end", no_place);
                continue;
            }
            if (op->dest >= fn->place_count)
                return reject(error, op->span, "invalid destination place", no_place);
            const CfCheckedPlace *dest = &fn->places[op->dest];
            CfCheckedType type = dest->type;
            switch (op->opcode) {
            case CF_CHECKED_CONST:
                if (type == CF_CHECKED_OWNED_I64)
                    return reject(error, op->span, "cannot construct a heap owner from a constant", dest->name);
                if (!scalar_type(type))
                    return reject(error, op->span, "cannot construct a reference from a constant", dest->name);
                if (type == CF_CHECKED_BOOL && op->value.constant != 0 && op->value.constant != 1)
                    return reject(error, op->span, "invalid boolean constant", fn->places[op->dest].name);
                break;
            case CF_CHECKED_MOVE:
                if (op->value.source == op->dest)
                    return reject(error, op->span, "cannot move a place to itself", fn->places[op->dest].name);
                /* Fall through. */
            case CF_CHECKED_COPY:
                if (op->value.source >= fn->place_count || fn->places[op->value.source].type != type)
                    return reject(error, op->span,
                                  op->opcode == CF_CHECKED_MOVE ? "invalid move operand" : "invalid copy operand",
                                  fn->places[op->dest].name);
                if (exclusive_reference(type) && op->opcode == CF_CHECKED_COPY)
                    return reject(error, op->span, "cannot copy an exclusive reference", dest->name);
                if (cleanup) {
                    bool source_owner = is_initialized(cleanup->owners, op->value.source);
                    bool dest_owner = is_initialized(cleanup->owners, op->dest);
                    if (source_owner != dest_owner || (source_owner && op->opcode == CF_CHECKED_COPY))
                        return reject(error, op->span, "owning places require a move between owners",
                                      fn->places[op->value.source].name);
                }
                break;
            case CF_CHECKED_BORROW: {
                uint16_t place = op->value.borrow.place, loan = op->value.borrow.loan;
                if (!borrows || loan >= fn->loan_count || borrows->origins[loan] ||
                    !reference_type(type) || place >= fn->place_count)
                    return reject(error, op->span, "invalid loan definition", dest->name);
                CfCheckedType referent = fn->places[place].type;
                bool heap = referent == CF_CHECKED_OWNED_I64;
                if ((heap ? CF_CHECKED_I64 : referent) != pointee_type(type))
                    return reject(error, op->span, "invalid loan definition", dest->name);
                if (!heap && cleanup && is_initialized(cleanup->owners, place))
                    return reject(error, op->span, "cannot borrow a place scheduled for cleanup",
                                  fn->places[place].name);
                borrows->origins[loan] = op;
                uint64_t *mask = exclusive_reference(type) ? borrows->exclusive : borrows->shared;
                mask[place] |= UINT64_C(1) << loan;
                break;
            }
            case CF_CHECKED_LOAD:
            case CF_CHECKED_STORE: {
                uint16_t source = op->value.source;
                if (source >= fn->place_count)
                    return reject(error, op->span, "invalid indirect access", dest->name);
                bool load = op->opcode == CF_CHECKED_LOAD;
                const CfCheckedPlace *ref = load ? &fn->places[source] : dest;
                uint16_t scalar = load ? op->dest : source;
                if (!load && reference_type(ref->type) && !exclusive_reference(ref->type))
                    return reject(error, op->span, "cannot write through a shared reference", ref->name);
                if (!reference_type(ref->type) || fn->places[scalar].type != pointee_type(ref->type) ||
                    (cleanup && is_initialized(cleanup->owners, scalar)))
                    return reject(error, op->span, "invalid indirect access", ref->name);
                break;
            }
            case CF_CHECKED_STORAGE_LIVE:
            case CF_CHECKED_STORAGE_DEAD:
                if (!borrows || !scalar_type(type) || (cleanup && is_initialized(cleanup->owners, op->dest)))
                    return reject(error, op->span, "invalid storage lifetime operand", dest->name);
                break;
            case CF_CHECKED_RELEASE:
                if (type != CF_CHECKED_OWNED_I64)
                    return reject(error, op->span, "release requires a heap owner", dest->name);
                break;
            default:
                return reject(error, op->span, "unknown checked operation", no_place);
            }
        }

        switch (term->kind) {
        case CF_CHECKED_GOTO:
            if (term->target >= fn->block_count)
                return reject(error, term->span, "invalid jump target", no_place);
            break;
        case CF_CHECKED_BRANCH:
            if (term->value >= fn->place_count || fn->places[term->value].type != CF_CHECKED_BOOL)
                return reject(error, term->span, "branch requires a boolean place", no_place);
            if (term->target >= fn->block_count || term->otherwise >= fn->block_count)
                return reject(error, term->span, "invalid branch target", no_place);
            break;
        case CF_CHECKED_ALLOC:
            if (term->value >= fn->place_count || fn->places[term->value].type != CF_CHECKED_OWNED_I64)
                return reject(error, term->span, "allocation requires a heap owner destination", no_place);
            if (term->target >= fn->block_count || term->otherwise >= fn->block_count ||
                term->target == term->otherwise)
                return reject(error, term->span, "invalid allocation edges", no_place);
            break;
        case CF_CHECKED_RETURN:
            if (term->value < fn->place_count && reference_type(fn->places[term->value].type))
                return reject(error, term->span, "cannot return a local reference", fn->places[term->value].name);
            if (term->value < fn->place_count && fn->places[term->value].type == CF_CHECKED_OWNED_I64)
                return reject(error, term->span, "cannot return a local heap owner", fn->places[term->value].name);
            if (term->value >= fn->place_count || fn->places[term->value].type != fn->result)
                return reject(error, term->span, "return place has the wrong type", no_place);
            if (cleanup && is_initialized(cleanup->owners, term->value))
                return reject(error, term->span, "cannot return a place scheduled for cleanup",
                              fn->places[term->value].name);
            break;
        default:
            return reject(error, term->span, "unknown block terminator", no_place);
        }
    }
    if (next_op != fn->op_count)
        return reject(error, no_span, "operation table has entries outside blocks", no_place);
    for (uint16_t loan = 0; loan < fn->loan_count; loan++)
        if (!borrows->origins[loan])
            return reject(error, no_span, "missing loan definition", no_place);
    return true;
}

static uint16_t source_place(const CfCheckedOp *op) {
    switch (op->opcode) {
    case CF_CHECKED_COPY: case CF_CHECKED_MOVE: case CF_CHECKED_LOAD: case CF_CHECKED_STORE:
        return op->value.source;
    case CF_CHECKED_BORROW:
        return op->value.borrow.place;
    case CF_CHECKED_RELEASE:
        return op->dest;
    default:
        return WIRE_NONE;
    }
}

static bool writes_value(const CfCheckedOp *op) {
    switch (op->opcode) {
    case CF_CHECKED_CONST: case CF_CHECKED_COPY: case CF_CHECKED_MOVE: case CF_CHECKED_BORROW: case CF_CHECKED_LOAD:
        return true;
    default:
        return false;
    }
}

static bool changes_lifetime(const CfCheckedOp *op) {
    return op->opcode == CF_CHECKED_STORAGE_LIVE || op->opcode == CF_CHECKED_STORAGE_DEAD;
}

static void transfer_availability(uint64_t *facts, const CfCheckedOp *op) {
    if (op->opcode == CF_CHECKED_MOVE) clear_place(facts, op->value.source);
    if (writes_value(op)) initialize_place(facts, op->dest);
    else if (changes_lifetime(op) || op->opcode == CF_CHECKED_RELEASE) clear_place(facts, op->dest);
}

static bool updates_owner(const CfCheckedOp *op, const CleanupFacts *cleanup) {
    return (writes_value(op) || op->opcode == CF_CHECKED_RELEASE) && is_initialized(cleanup->owners, op->dest);
}

static void transfer_borrows(const CfCheckedFunction *fn, const CfCheckedOp *op,
                             const BorrowFacts *borrows, BorrowState *state) {
    switch (op->opcode) {
    case CF_CHECKED_BORROW: {
        uint64_t bit = UINT64_C(1) << op->value.borrow.loan;
        state->active |= bit;
        state->references[borrows->reference_index[op->dest]] = (ReferenceLoans){.live = bit};
        break;
    }
    case CF_CHECKED_END_LOAN: {
        uint64_t bit = UINT64_C(1) << op->value.loan;
        state->active &= ~bit;
        /* A later execution of the same borrow cannot revive earlier aliases. */
        for (uint8_t i = 0; i < borrows->reference_count; i++) {
            ReferenceLoans *ref = &state->references[i];
            ref->ended |= ref->live & bit;
            ref->live &= ~bit;
        }
        break;
    }
    case CF_CHECKED_COPY: case CF_CHECKED_MOVE:
        if (reference_type(fn->places[op->dest].type)) {
            ReferenceLoans *source = &state->references[borrows->reference_index[op->value.source]];
            state->references[borrows->reference_index[op->dest]] = *source;
            if (op->opcode == CF_CHECKED_MOVE) *source = (ReferenceLoans){0};
        }
        break;
    case CF_CHECKED_STORAGE_LIVE:
        clear_place(state->dead_storage, op->dest);
        break;
    case CF_CHECKED_STORAGE_DEAD:
        initialize_place(state->dead_storage, op->dest);
        break;
    default:
        break;
    }
}

static bool consumes_place(const CfCheckedOp *op, uint16_t place) {
    return (op->opcode == CF_CHECKED_MOVE && op->value.source == place) ||
           (op->opcode == CF_CHECKED_RELEASE && op->dest == place);
}

static const CfCheckedOp *last_place_change(const CfCheckedFunction *fn, uint32_t first,
                                            uint32_t end, uint16_t place) {
    while (end > first) {
        const CfCheckedOp *op = &fn->ops[--end];
        if (((writes_value(op) || changes_lifetime(op)) && op->dest == place) ||
            consumes_place(op, place))
            return op;
    }
    return NULL;
}

/* Find one move or release that reaches the failed read without a reinitialization.
 * The solver needs only availability bits. Diagnostic tracking starts here. */
static const CfCheckedOp *unavailable_origin(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                                             uint16_t block, uint32_t read_op, uint16_t place) {
    const CfCheckedOp *change = last_place_change(fn, fn->blocks[block].first_op, read_op, place);
    if (change) return consumes_place(change, place) ? change : NULL;
    if (fn->block_count == 1 && fn->blocks[0].term.kind == CF_CHECKED_RETURN) return NULL;

    uint16_t pending[CF_CHECKED_MAX_BLOCKS] = {block};
    bool visited[CF_CHECKED_MAX_BLOCKS] = {false};
    unsigned count = 1;
    while (count) {
        uint16_t target = pending[--count];
        for (uint16_t b = 0; b < fn->block_count; b++) {
            if (visited[b] || scratch->status[b] == UNREACHED) continue;
            const CfCheckedBlock *pred = &fn->blocks[b];
            const CfCheckedTerm *term = &pred->term;
            if (term->kind == CF_CHECKED_RETURN ||
                (term->target != target && (!has_two_edges(term->kind) || term->otherwise != target)))
                continue;
            if (term->kind == CF_CHECKED_ALLOC && term->value == place && term->target == target)
                continue;
            visited[b] = true;
            change = last_place_change(fn, pred->first_op, pred->first_op + pred->op_count, place);
            if (change && consumes_place(change, place)) return change;
            if (!change) pending[count++] = b;
        }
    }
    return NULL;
}

static bool reject_read(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                        uint16_t block, uint32_t read_op, uint16_t place, CfCheckedSpan span,
                        CfCheckedError *error) {
    if (!error) return false;
    const CfCheckedOp *origin = unavailable_origin(fn, scratch, block, read_op, place);
    if (origin && origin->opcode == CF_CHECKED_RELEASE) {
        reject(error, span, "read of possibly released owner", fn->places[place].name);
        error->release_span = origin->span;
        return false;
    }
    if (origin) {
        reject(error, span, "read of possibly moved-from place", fn->places[place].name);
        error->move_span = origin->span;
        return false;
    }
    return reject(error, span, "read of possibly uninitialized place", fn->places[place].name);
}

static bool reject_loan(CfCheckedError *error, CfCheckedSpan span, const char *message, CfStr place,
                        const BorrowFacts *borrows, uint64_t loans) {
    reject(error, span, message, place);
    if (error && loans) error->loan_span = borrows->origins[__builtin_ctzll(loans)]->span;
    return false;
}

static bool check_access(const CfCheckedPlace *places, uint16_t place, CfCheckedSpan span,
                         bool write, bool starts_storage, const BorrowFacts *borrows,
                         const BorrowState *state, CfCheckedError *error) {
    if (!starts_storage && is_initialized(state->dead_storage, place))
        return reject(error, span, "access to storage outside its lifetime", places[place].name);
    uint64_t loans = state->active & borrows->exclusive[place];
    if (write) loans |= state->active & borrows->shared[place];
    if (loans)
        return reject_loan(error, span, "access conflicts with an active loan", places[place].name,
                           borrows, loans);
    return true;
}

static bool check_reference(const CfCheckedPlace *places, uint16_t place, CfCheckedSpan span,
                            const BorrowFacts *borrows, const BorrowState *state, CfCheckedError *error) {
    ReferenceLoans ref = state->references[borrows->reference_index[place]];
    if (ref.ended)
        return reject_loan(error, span, "use of a reference after its loan ended", places[place].name,
                           borrows, ref.ended);
    if (!ref.live)
        return reject(error, span, "reference has no live loan", places[place].name);
    return true;
}

static bool check_borrow_accesses(const CfCheckedFunction *fn, const CfCheckedOp *op, uint16_t source,
                                  const BorrowFacts *borrows, const BorrowState *state,
                                  CfCheckedError *error) {
    const CfCheckedPlace *places = fn->places;
    if (op->opcode == CF_CHECKED_BORROW) {
        uint64_t loan = UINT64_C(1) << op->value.borrow.loan;
        if (state->active & loan)
            return reject_loan(error, op->span, "borrow site already has an active loan", places[source].name,
                               borrows, loan);
    }
    if (source != WIRE_NONE) {
        bool write = op->opcode == CF_CHECKED_MOVE || op->opcode == CF_CHECKED_RELEASE ||
            (op->opcode == CF_CHECKED_BORROW && exclusive_reference(places[op->dest].type));
        if (reference_type(places[source].type)) {
            if (!check_reference(places, source, op->span, borrows, state, error)) return false;
        } else if (!check_access(places, source, op->span, write, false, borrows, state, error)) {
            return false;
        }
    }
    if (op->opcode == CF_CHECKED_STORE)
        return check_reference(places, op->dest, op->span, borrows, state, error);
    if ((writes_value(op) || changes_lifetime(op)) && !reference_type(places[op->dest].type))
        return check_access(places, op->dest, op->span, true, op->opcode == CF_CHECKED_STORAGE_LIVE,
                            borrows, state, error);
    return true;
}

static bool verify_block_reads(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                               uint16_t b, uint64_t *facts, CleanupFacts *cleanup,
                               const BorrowFacts *borrows, BorrowState *state, CfCheckedError *error) {
    const CfCheckedBlock *block = &fn->blocks[b];
    uint32_t end = block->first_op + block->op_count;
    for (uint32_t i = block->first_op; i < end; i++) {
        const CfCheckedOp *op = &fn->ops[i];
        uint16_t source = source_place(op);
        if (source != WIRE_NONE && !is_initialized(facts, source))
            return reject_read(fn, scratch, b, i, source, op->span, error);
        if (borrows) {
            if (op->opcode == CF_CHECKED_STORE && !is_initialized(facts, op->dest))
                return reject_read(fn, scratch, b, i, op->dest, op->span, error);
            if (!check_borrow_accesses(fn, op, source, borrows, state, error)) return false;
            transfer_borrows(fn, op, borrows, state);
        }
        if (cleanup && updates_owner(op, cleanup)) {
            if (writes_value(op) && is_initialized(cleanup->possible[b], op->dest))
                return reject(error, op->span, "write would replace a possibly live owner",
                              fn->places[op->dest].name);
            transfer_availability(cleanup->possible[b], op);
        }
        transfer_availability(facts, op);
    }
    const CfCheckedTerm *term = &block->term;
    if (term->kind == CF_CHECKED_GOTO) return true;
    if (term->kind == CF_CHECKED_ALLOC) {
        if (borrows && !check_access(fn->places, term->value, term->span, true, false, borrows, state, error))
            return false;
        if (is_initialized(cleanup->possible[b], term->value))
            return reject(error, term->span, "allocation would replace a possibly live owner",
                          fn->places[term->value].name);
        return true;
    }
    if (!is_initialized(facts, term->value))
        return reject_read(fn, scratch, b, end, term->value, term->span, error);
    if (term->kind == CF_CHECKED_RETURN && borrows && cleanup && cleanup->has_heap) {
        for (uint16_t i = 0; i < fn->drop_count; i++) {
            uint16_t owner = fn->drop_order[i];
            if (fn->places[owner].type == CF_CHECKED_OWNED_I64 &&
                !check_access(fn->places, owner, term->span, true, false, borrows, state, error))
                return false;
        }
    }
    return !borrows || check_access(fn->places, term->value, term->span, false, false, borrows, state, error);
}

static bool merge_possible(uint64_t *input, const uint64_t *from, unsigned words) {
    bool changed = false;
    for (unsigned w = 0; w < words; w++) {
        uint64_t joined = input[w] | from[w];
        changed |= joined != input[w];
        input[w] = joined;
    }
    return changed;
}

static bool merge_borrows(BorrowState *input, const BorrowState *state, unsigned words, unsigned references) {
    bool changed = merge_possible(&input->active, &state->active, 1);
    changed |= merge_possible(input->dead_storage, state->dead_storage, words);
    for (unsigned i = 0; i < references; i++) {
        ReferenceLoans *ref = &input->references[i];
        changed |= merge_possible(&ref->live, &state->references[i].live, 1);
        changed |= merge_possible(&ref->ended, &state->references[i].ended, 1);
    }
    return changed;
}

static void merge_predecessor(CfCheckedScratch *scratch, unsigned *pending,
                              unsigned words, uint16_t target, const uint64_t *facts,
                              CleanupFacts *cleanup, const uint64_t *possible,
                              BorrowFacts *borrows, const BorrowState *state) {
    uint64_t *input = scratch->initialized[target];
    bool changed = scratch->status[target] == UNREACHED;
    if (changed) {
        memcpy(input, facts, words * sizeof(*facts));
        if (cleanup) memcpy(cleanup->possible[target], possible, words * sizeof(*possible));
        if (borrows) borrows->inputs[target] = *state;
    } else {
        for (unsigned w = 0; w < words; w++) {
            uint64_t joined = input[w] & facts[w];
            changed |= joined != input[w];
            input[w] = joined;
        }
        if (cleanup) changed |= merge_possible(cleanup->possible[target], possible, words);
        if (borrows) changed |= merge_borrows(&borrows->inputs[target], state, words, borrows->reference_count);
    }
    if (changed && scratch->status[target] != QUEUED) {
        scratch->status[target] = QUEUED;
        scratch->pending[(*pending)++] = target;
    }
}

static bool verify(const CfCheckedFunction *fn, CfCheckedScratch *scratch,
                   CleanupFacts *cleanup, BorrowFacts *borrows, CfCheckedError *error) {
    if (error) *error = (CfCheckedError){0};
    if (!verify_structure(fn, cleanup, borrows, error)) return false;

    unsigned words = (fn->place_count + 63u) / 64u;
    uint64_t facts[CF_CHECKED_PLACE_WORDS] = {0};
    for (uint16_t p = 0; p < fn->param_count; p++) initialize_place(facts, p);
    BorrowState *state = borrows ? &borrows->working : NULL;
    if (!cleanup && fn->block_count == 1 && fn->blocks[0].term.kind == CF_CHECKED_RETURN)
        return verify_block_reads(fn, scratch, 0, facts, NULL, borrows, state, error);

    uint64_t possible[CF_CHECKED_PLACE_WORDS];
    if (cleanup) {
        for (unsigned w = 0; w < words; w++) possible[w] = facts[w] & cleanup->owners[w];
    }
    memset(scratch->status, UNREACHED, fn->block_count * sizeof(scratch->status[0]));
    unsigned pending = 0;
    merge_predecessor(scratch, &pending, words, 0, facts, cleanup, possible, borrows, state);
    while (pending) {
        uint16_t b = scratch->pending[--pending];
        const CfCheckedBlock *block = &fn->blocks[b];
        scratch->status[b] = PROCESSED;
        memcpy(facts, scratch->initialized[b], words * sizeof(*facts));
        if (cleanup) memcpy(possible, cleanup->possible[b], words * sizeof(*possible));
        if (borrows) *state = borrows->inputs[b];
        for (uint32_t i = block->first_op; i < block->first_op + block->op_count; i++) {
            const CfCheckedOp *op = &fn->ops[i];
            transfer_availability(facts, op);
            if (cleanup && updates_owner(op, cleanup))
                transfer_availability(possible, op);
            if (borrows) transfer_borrows(fn, op, borrows, state);
        }
        const CfCheckedTerm *term = &block->term;
        if (term->kind == CF_CHECKED_ALLOC) {
            merge_predecessor(scratch, &pending, words, term->otherwise, facts, cleanup, possible, borrows, state);
            initialize_place(facts, term->value);
            initialize_place(possible, term->value);
        }
        if (term->kind != CF_CHECKED_RETURN)
            merge_predecessor(scratch, &pending, words, term->target, facts, cleanup, possible, borrows, state);
        if (term->kind == CF_CHECKED_BRANCH)
            merge_predecessor(scratch, &pending, words, term->otherwise, facts, cleanup, possible, borrows, state);
    }

    /* Check every reachable read with the converged input facts. Solving
     * assumes transfers succeed. This pass proves their source reads. */
    for (uint16_t b = 0; b < fn->block_count; b++) {
        if (scratch->status[b] == UNREACHED) continue;
        memcpy(facts, scratch->initialized[b], words * sizeof(*facts));
        if (borrows) *state = borrows->inputs[b];
        if (!verify_block_reads(fn, scratch, b, facts, cleanup, borrows, state, error)) return false;
        if (cleanup && fn->blocks[b].term.kind == CF_CHECKED_RETURN) {
            /* Save the return-edge facts for lowering after the worklist is done. */
            memcpy(scratch->initialized[b], facts, words * sizeof(*facts));
            for (unsigned w = 0; w < words; w++)
                cleanup->conditional[w] |= cleanup->possible[b][w] & ~facts[w];
        }
    }
    return true;
}

static __attribute__((noinline)) bool verify_borrows(const CfCheckedFunction *fn, CfCheckedScratch *scratch,
                                                     CleanupFacts *cleanup, CfCheckedError *error) {
    /* Structure validation diagnoses malformed counts before accessing inputs. */
    unsigned blocks = fn->block_count > 0 && fn->block_count <= CF_CHECKED_MAX_BLOCKS ? fn->block_count : 1;
    BorrowState inputs[blocks];
    BorrowFacts borrows = {.inputs = inputs};
    return verify(fn, scratch, cleanup, &borrows, error);
}

static bool verify_function(const CfCheckedFunction *fn, CfCheckedScratch *scratch,
                            CleanupFacts *cleanup, CfCheckedError *error) {
    if (fn->loan_count) return verify_borrows(fn, scratch, cleanup, error);
    return verify(fn, scratch, cleanup, NULL, error);
}

static __attribute__((noinline)) bool verify_owners(const CfCheckedFunction *fn,
                                                    CfCheckedScratch *scratch, CfCheckedError *error) {
    CleanupFacts cleanup;
    return verify_function(fn, scratch, &cleanup, error);
}

bool cf_checked_verify(const CfCheckedFunction *fn, CfCheckedScratch *scratch, CfCheckedError *error) {
    if (fn->drop_count) return verify_owners(fn, scratch, error);
    return verify_function(fn, scratch, NULL, error);
}

static CType abi_type(CfCheckedType type) {
    return (CType){.base = type == CF_CHECKED_BOOL ? TY_BOOL : TY_I64};
}

static uint8_t place_flags(const CfCheckedFunction *fn, uint16_t place) {
    return fn->places[place].type == CF_CHECKED_BOOL ? FLAG_BOOL | FLAG_NONNEG : 0;
}

static uint16_t lower_slot(const CfCheckedFunction *fn, uint16_t *values, uint16_t place) {
    if (values[place] == WIRE_NONE) {
        uint8_t flags = place_flags(fn, place);
        bool abi_bool = place < fn->param_count && fn->places[place].type == CF_CHECKED_BOOL;
        uint16_t wire = cf_ir_append(OP_FFLOP_RD, FLAG_PURE | (abi_bool ? 0 : flags), 0,
                                     WIRE_NONE, WIRE_NONE, WIRE_NONE, place);
        /* A caller may leave the bits above the incoming bool byte unset. */
        if (abi_bool)
            wire = cf_ir_append(OP_UXTB, FLAG_PURE | flags, 0, wire, WIRE_NONE, WIRE_NONE, 0);
        values[place] = wire;
    }
    return values[place];
}

static uint16_t stack_address(uint16_t offset) {
    return cf_ir_append(OP_STACK_ADDR, FLAG_PURE, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, offset);
}

static uint8_t scalar_mem_kind(CfCheckedType type) {
    return type == CF_CHECKED_BOOL ? MEM_U8 : MEM_I64;
}

static uint16_t load_scalar(const CfCheckedFunction *fn, uint16_t dest, uint16_t address) {
    return cf_ir_append(OP_MEM_LD, FLAG_PURE | place_flags(fn, dest), scalar_mem_kind(fn->places[dest].type),
                        address, WIRE_NONE, WIRE_NONE, 0);
}

static void store_scalar(const CfCheckedFunction *fn, uint16_t source, uint16_t address, uint16_t wire) {
    cf_ir_append(OP_MEM_ST, 0, scalar_mem_kind(fn->places[source].type),
                 address, WIRE_NONE, wire, 0);
}

static uint16_t lower_read(const CfCheckedFunction *fn, uint16_t *values, const uint16_t *offsets, uint16_t place) {
    if (offsets && offsets[place] != WIRE_NONE)
        return load_scalar(fn, place, stack_address(offsets[place]));
    return lower_slot(fn, values, place);
}

static void lower_value(const CfCheckedFunction *fn, uint16_t *values, const uint16_t *offsets,
                        uint16_t place, uint16_t wire, uint8_t flags) {
    if (offsets && offsets[place] != WIRE_NONE) {
        store_scalar(fn, place, stack_address(offsets[place]), wire);
    } else {
        values[place] = wire;
        cf_ir_append(OP_FFLOP_WR, flags, 0, wire, WIRE_NONE, WIRE_NONE, place);
    }
}

static void write_drop_flag(uint16_t flag, uint16_t *values, bool live) {
    uint8_t flags = FLAG_BOOL | FLAG_NONNEG;
    uint16_t wire = cf_ir_append(OP_CONST, FLAG_PURE | flags, 0, WIRE_NONE, WIRE_NONE,
                                 WIRE_NONE, cf_add_const(live));
    values[flag] = wire;
    cf_ir_append(OP_FFLOP_WR, flags, 0, wire, WIRE_NONE, WIRE_NONE, flag);
}

static void lower_allocation(const CfCheckedTerm *term, const CleanupFacts *cleanup,
                             const CfCheckedDropHook *hook, IPCore *core, uint16_t *values,
                             uint32_t label_base, uint16_t block) {
    uint16_t address = hook->allocate(core, sizeof(int64_t), hook->context);
    cf_ir_append(OP_BRZ, 0, 0, address, WIRE_NONE, WIRE_NONE, label_base + term->otherwise);
    uint16_t zero = cf_ir_append(OP_CONST, FLAG_PURE | FLAG_NONNEG, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE,
                                 cf_add_const(0));
    cf_ir_append(OP_MEM_ST, 0, MEM_I64, address, WIRE_NONE, zero, 0);
    cf_ir_append(OP_FFLOP_WR, 0, 0, address, WIRE_NONE, WIRE_NONE, term->value);
    uint16_t flag = cleanup->flags[term->value];
    if (flag != WIRE_NONE) write_drop_flag(flag, values, true);
    if (term->target != block + 1)
        cf_ir_append(OP_JMP, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + term->target);
}

static void lower_drops(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                        const CleanupFacts *cleanup, const CfCheckedDropHook *hook,
                        IPCore *core, uint16_t b, uint16_t *values) {
    if (scratch->status[b] == UNREACHED) return;
    for (uint16_t i = 0; i < fn->drop_count; i++) {
        uint16_t owner = fn->drop_order[i];
        if (!is_initialized(cleanup->possible[b], owner)) continue;
        bool conditional = !is_initialized(scratch->initialized[b], owner);
        uint32_t skip = 0;
        if (conditional) {
            uint16_t flag = cleanup->flags[owner];
            uint16_t wire = values[flag];
            if (wire == WIRE_NONE)
                wire = cf_ir_append(OP_FFLOP_RD, FLAG_PURE | FLAG_BOOL | FLAG_NONNEG, 0,
                                     WIRE_NONE, WIRE_NONE, WIRE_NONE, flag);
            skip = cf_new_label(0);
            cf_ir_append(OP_BRZ, 0, 0, wire, WIRE_NONE, WIRE_NONE, skip);
        }
        uint16_t value = lower_slot(fn, values, owner);
        hook->emit(core, owner, value, hook->context);
        if (conditional)
            cf_ir_append(OP_LABEL, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, skip);
    }
}

static bool entry_is_targeted(const CfCheckedFunction *fn) {
    for (uint16_t b = 0; b < fn->block_count; b++) {
        const CfCheckedTerm *term = &fn->blocks[b].term;
        if (term->kind != CF_CHECKED_RETURN &&
            (term->target == 0 || (has_two_edges(term->kind) && term->otherwise == 0)))
            return true;
    }
    return false;
}

static bool lower_verified(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                           CleanupFacts *cleanup, const CfCheckedDropHook *hook,
                           CfCheckedError *error) {
    /* A read may also normalize an incoming boolean before use. */
    uint64_t nodes = 3 * fn->op_count + 5 * fn->block_count, rtl_blocks = 2 * fn->block_count;
    uint32_t labels = fn->block_count;
    uint16_t slots = fn->place_count;
    uint16_t stack_offsets[MAX_LOCALS], frame = 0;
    const uint16_t *offsets = NULL;
    bool hosted_arm64 = g_cf.target_arch == ARCH_ARM64 && g_cf.target_os != CF_OS_WINDOWS &&
                        !(g_cf.cli_flags & (CLI_VERILOG | CLI_BARE_METAL));
    if (cleanup && cleanup->has_heap) {
        if (!hosted_arm64)
            return reject(error, (CfCheckedSpan){0}, "checked heap owners require hosted ARM64 lowering", (CfStr){0});
        if (!hook->allocate || !hook->max_alloc_nodes)
            return reject(error, (CfCheckedSpan){0}, "checked heap owners require an allocation hook", (CfStr){0});
        for (uint32_t i = 0; i < fn->op_count; i++)
            if (fn->ops[i].opcode == CF_CHECKED_RELEASE) nodes += 1u + hook->max_nodes;
        for (uint16_t b = 0; b < fn->block_count; b++)
            if (fn->blocks[b].term.kind == CF_CHECKED_ALLOC) nodes += 5u + hook->max_alloc_nodes;
    }
    if (fn->loan_count) {
        if (!hosted_arm64)
            return reject(error, (CfCheckedSpan){0}, "checked references require hosted ARM64 lowering", (CfStr){0});
        memset(stack_offsets, 0xff, sizeof(stack_offsets));
        offsets = stack_offsets;
        for (uint32_t i = 0; i < fn->op_count; i++) {
            const CfCheckedOp *op = &fn->ops[i];
            if (op->opcode != CF_CHECKED_BORROW) continue;
            uint16_t place = op->value.borrow.place;
            if (fn->places[place].type == CF_CHECKED_OWNED_I64) continue;
            if (stack_offsets[place] != WIRE_NONE) continue;
            stack_offsets[place] = frame;
            frame += 8;
            if (place < fn->param_count) nodes += 4;
        }
        /* An operation can read and write through two distinct stack addresses. */
        nodes += fn->op_count;
    }
    if (cleanup) {
        memset(cleanup->flags, 0xff, sizeof(cleanup->flags));
        for (uint16_t i = 0; i < fn->drop_count; i++) {
            uint16_t owner = fn->drop_order[i];
            if (is_initialized(cleanup->conditional, owner)) cleanup->flags[owner] = slots++;
        }
        if (slots != fn->place_count) {
            nodes += 2u * (slots - fn->place_count);
            for (uint32_t i = 0; i < fn->op_count; i++) {
                const CfCheckedOp *op = &fn->ops[i];
                if (updates_owner(op, cleanup) && cleanup->flags[op->dest] != WIRE_NONE) nodes += 2;
                if (op->opcode == CF_CHECKED_MOVE && cleanup->flags[op->value.source] != WIRE_NONE)
                    nodes += 2;
            }
            rtl_blocks++;
        }
        for (uint16_t b = 0; b < fn->block_count; b++) {
            if (scratch->status[b] == UNREACHED || fn->blocks[b].term.kind != CF_CHECKED_RETURN)
                continue;
            for (uint16_t i = 0; i < fn->drop_count; i++) {
                uint16_t owner = fn->drop_order[i];
                if (!is_initialized(cleanup->possible[b], owner)) continue;
                nodes += 2u + hook->max_nodes;
                rtl_blocks += hook->max_nodes;
                if (!is_initialized(scratch->initialized[b], owner)) {
                    nodes += 3;
                    rtl_blocks += 2;
                    labels++;
                }
            }
        }
    }
    if (g_cf.core_count >= MAX_CORES || slots > MAX_LOCALS ||
        labels > MAX_LABELS - g_cf.label_count || nodes > MAX_NODES - g_cf.node_count ||
        ((g_cf.cli_flags & CLI_VERILOG) && rtl_blocks > MAX_VERILOG_BLOCKS))
        return reject(error, (CfCheckedSpan){0}, "checked function exceeds netlist capacity", (CfStr){0});

    IPCore *core = &g_cf.cores[g_cf.core_count++];
    cf_reset_core(core);
    strcpy(core->name, fn->name);
    core->is_defined = true;
    core->has_checked_memory = cleanup != NULL || offsets != NULL;
    core->no_inline = core->has_checked_memory;
    core->local_mem_bytes = (frame + 15u) & ~15u;
    core->ret_type = abi_type(fn->result);
    core->num_params = (uint8_t)fn->param_count;
    core->param_offset = cf_reserve_param_types(core->num_params);
    for (uint16_t p = 0; p < fn->param_count; p++)
        g_cf.param_types[core->param_offset + p] = abi_type(fn->places[p].type);
    for (uint16_t p = 0; p < slots; p++) {
        cf_add_core_slot(core, (FlopSlot){0});
        cf_flop_count(core, false);
    }

    uint32_t label_base = g_cf.label_count;
    g_cf.label_count += fn->block_count;
    core->start_node = g_cf.node_count;
    uint16_t values[MAX_LOCALS];
    bool label_entry = slots == fn->place_count || entry_is_targeted(fn);
    if (cleanup) {
        /* Initialize once on entry, keeping the writes outside back edges.
         * An untargeted entry can share its RTL state with these writes. */
        for (uint16_t i = 0; i < fn->drop_count; i++) {
            uint16_t owner = fn->drop_order[i];
            if (cleanup->flags[owner] != WIRE_NONE)
                write_drop_flag(cleanup->flags[owner], values, owner < fn->param_count);
        }
    }
    if (offsets) {
        for (uint16_t p = 0; p < fn->param_count; p++) {
            if (offsets[p] == WIRE_NONE) continue;
            values[p] = WIRE_NONE;
            uint16_t wire = lower_slot(fn, values, p);
            store_scalar(fn, p, stack_address(offsets[p]), wire);
        }
    }
    for (uint16_t b = 0; b < fn->block_count; b++) {
        const CfCheckedBlock *block = &fn->blocks[b];
        /* Within a block, reads use the latest wire. A flip-flop read in
         * the same RTL state would see the value before the clock edge. */
        for (uint16_t p = 0; p < slots; p++) values[p] = WIRE_NONE;
        if (b != 0 || label_entry)
            cf_ir_append(OP_LABEL, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + b);
        for (uint32_t i = block->first_op; i < block->first_op + block->op_count; i++) {
            const CfCheckedOp *op = &fn->ops[i];
            if (op->opcode == CF_CHECKED_RELEASE) {
                uint16_t owner = op->dest;
                hook->emit(core, owner, lower_slot(fn, values, owner), hook->context);
                values[owner] = WIRE_NONE;
                if (cleanup->flags[owner] != WIRE_NONE) write_drop_flag(cleanup->flags[owner], values, false);
                continue;
            }
            if (op->opcode == CF_CHECKED_STORE) {
                uint16_t wire = lower_read(fn, values, offsets, op->value.source);
                uint16_t address = lower_slot(fn, values, op->dest);
                store_scalar(fn, op->value.source, address, wire);
                continue;
            }
            if (!writes_value(op)) continue;
            uint8_t flags = place_flags(fn, op->dest);
            uint16_t wire;
            if (op->opcode == CF_CHECKED_CONST) {
                if (op->value.constant >= 0) flags |= FLAG_NONNEG;
                wire = cf_ir_append(OP_CONST, FLAG_PURE | flags, 0, WIRE_NONE, WIRE_NONE,
                                    WIRE_NONE, cf_add_const(op->value.constant));
            } else if (op->opcode == CF_CHECKED_BORROW) {
                uint16_t place = op->value.borrow.place;
                wire = offsets[place] == WIRE_NONE ? lower_slot(fn, values, place) : stack_address(offsets[place]);
            } else if (op->opcode == CF_CHECKED_LOAD) {
                wire = load_scalar(fn, op->dest, lower_slot(fn, values, op->value.source));
            } else {
                wire = lower_read(fn, values, offsets, op->value.source);
                if (op->opcode == CF_CHECKED_MOVE) values[op->value.source] = WIRE_NONE;
            }
            lower_value(fn, values, offsets, op->dest, wire, flags);
            if (cleanup) {
                uint16_t dest_flag = cleanup->flags[op->dest];
                if (dest_flag != WIRE_NONE) write_drop_flag(dest_flag, values, true);
                if (op->opcode == CF_CHECKED_MOVE) {
                    uint16_t source_flag = cleanup->flags[op->value.source];
                    if (source_flag != WIRE_NONE) write_drop_flag(source_flag, values, false);
                }
            }
        }
        const CfCheckedTerm *term = &block->term;
        switch (term->kind) {
        case CF_CHECKED_GOTO:
            if (term->target != b + 1)
                cf_ir_append(OP_JMP, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + term->target);
            break;
        case CF_CHECKED_BRANCH: {
            uint16_t condition = lower_read(fn, values, offsets, term->value);
            bool true_falls_through = term->target == b + 1;
            uint16_t target = true_falls_through ? term->otherwise : term->target;
            cf_ir_append(true_falls_through ? OP_BRZ : OP_BRNZ, 0, 0, condition,
                         WIRE_NONE, WIRE_NONE, label_base + target);
            if (!true_falls_through && term->otherwise != b + 1)
                cf_ir_append(OP_JMP, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + term->otherwise);
            break;
        }
        case CF_CHECKED_RETURN: {
            uint16_t result = lower_read(fn, values, offsets, term->value);
            if (cleanup) lower_drops(fn, scratch, cleanup, hook, core, b, values);
            cf_ir_append(OP_RET, 0, 0, result, WIRE_NONE, WIRE_NONE, 0);
            break;
        }
        case CF_CHECKED_ALLOC:
            lower_allocation(term, cleanup, hook, core, values, label_base, b);
            break;
        }
    }
    core->end_node = g_cf.node_count;
    return true;
}

bool cf_checked_lower(const CfCheckedFunction *fn, CfCheckedScratch *scratch, CfCheckedError *error) {
    if (fn->drop_count)
        return reject(error, (CfCheckedSpan){0}, "checked owners require a cleanup hook", (CfStr){0});
    return verify_function(fn, scratch, NULL, error) && lower_verified(fn, scratch, NULL, NULL, error);
}

bool cf_checked_lower_with_cleanup(const CfCheckedFunction *fn, CfCheckedScratch *scratch,
                                   const CfCheckedDropHook *hook, CfCheckedError *error) {
    if (!fn->drop_count) return cf_checked_lower(fn, scratch, error);
    if (!hook || !hook->emit)
        return reject(error, (CfCheckedSpan){0}, "checked owners require a cleanup hook", (CfStr){0});
    CleanupFacts cleanup;
    return verify_function(fn, scratch, &cleanup, error) && lower_verified(fn, scratch, &cleanup, hook, error);
}
