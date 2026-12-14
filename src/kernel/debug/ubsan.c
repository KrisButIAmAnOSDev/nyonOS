#include "kernel/kprintf/kprintf.h"
#include "kernel/multitask/task.h"

struct ubsan_source_location {
    const char *filename;
    uint32_t line;
    uint32_t column;
};

static void ubsan_report(const char *what, void *data) {
    struct task *t = task_current();
    struct ubsan_source_location *loc = (struct ubsan_source_location *)data;
    if (loc && loc->filename)
        kprintf(PRINT_SERIAL, "UBSAN: %s at %s:%u:%u (pid=%u)\n",
                what, loc->filename, loc->line, loc->column, t ? t->pid : 0);
    else
        kprintf(PRINT_SERIAL, "UBSAN: %s (pid=%u)\n", what, t ? t->pid : 0);
}

void __ubsan_handle_type_mismatch_v1(void *data, uintptr_t ptr) {
    struct task *t = task_current();
    if (!data) {
        kprintf(PRINT_SERIAL, "UBSAN: type mismatch (no data, pid=%u)\n", t ? t->pid : 0);
        return;
    }
    struct ubsan_source_location *loc = (struct ubsan_source_location *)data;
    uint8_t log_align = *(uint8_t *)((uint8_t *)data + 24);
    uint8_t kind = *(uint8_t *)((uint8_t *)data + 25);
    const char *reason = kind == 0 ? "load" : kind == 1 ? "store" : "member";
    uintptr_t mask = log_align < 64 ? (((uintptr_t)1 << log_align) - 1) : UINTPTR_MAX;
    const char *detail = !ptr ? "null" : (ptr & mask) ? "misaligned" : "too-small";
    kprintf(PRINT_SERIAL, "UBSAN: type mismatch %s %s at %s:%u (pid=%u)\n",
            reason, detail, loc->filename ? loc->filename : "?", loc->line, t ? t->pid : 0);
}

#define UBSAN_HANDLER(name, msg) \
    void name(void *data, ...) { ubsan_report(msg, data); }

UBSAN_HANDLER(__ubsan_handle_add_overflow, "signed integer overflow in addition")
UBSAN_HANDLER(__ubsan_handle_sub_overflow, "signed integer overflow in subtraction")
UBSAN_HANDLER(__ubsan_handle_mul_overflow, "signed integer overflow in multiplication")
UBSAN_HANDLER(__ubsan_handle_negate_overflow, "signed integer overflow in negation")
UBSAN_HANDLER(__ubsan_handle_divrem_overflow, "division overflow")
UBSAN_HANDLER(__ubsan_handle_shift_out_of_bounds, "shift out of bounds")
UBSAN_HANDLER(__ubsan_handle_out_of_bounds, "array index out of bounds")
UBSAN_HANDLER(__ubsan_handle_pointer_overflow, "pointer overflow")
UBSAN_HANDLER(__ubsan_handle_load_invalid_value, "load of invalid value")
UBSAN_HANDLER(__ubsan_handle_invalid_builtin, "invalid builtin")
