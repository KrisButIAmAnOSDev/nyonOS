#include "keyboard.h"
#include "kernel/kprintf/kprintf.h"
#include "arch/x86_64/pic/pic.h"
#include "arch/x86_64/pit/pit.h"
#include "kernel/multitask/task.h"
#include "kernel/tty/tty.h"
#include "kernel/fd/fd.h"
#include "abi/abi.h"
#include <stdbool.h>
#include "kernel/sync/preempt.h"

static void keyboard_deliver(char c);

#define KEYBOARD_BUFFER_SIZE 1024
static char keyboard_buffer[KEYBOARD_BUFFER_SIZE];
static size_t buffer_head = 0;
static size_t buffer_tail = 0;
static bool shift_pressed = false;
static bool caps_lock = false;
static bool ctrl_pressed = false;
static bool alt_pressed = false;

#define INPUT_EVENT_RING 256
static struct sys_input_event input_ring[INPUT_EVENT_RING];
static uint32_t input_ring_head;
static uint32_t input_ring_tail;
static char input_wait_chan;
static bool input_e0;

void keyboard_event_push(uint16_t code, int32_t value) {
    uint64_t t = pit_get_ticks();
    struct sys_input_event ev;
    ev.sec = t / 1000;
    ev.nsec = (t % 1000) * 1000000ULL;
    ev.type = SYS_EV_KEY;
    ev.code = code;
    ev.value = value;
    preempt_disable();
    input_ring[input_ring_tail] = ev;
    input_ring_tail = (input_ring_tail + 1) % INPUT_EVENT_RING;
    if (input_ring_head == input_ring_tail)
        input_ring_head = (input_ring_head + 1) % INPUT_EVENT_RING;
    preempt_enable();
    task_wake_chan(&input_wait_chan);
    poll_notify();
}

uint32_t keyboard_event_seq(void) {
    return (input_ring_tail + INPUT_EVENT_RING - 1) % INPUT_EVENT_RING;
}

bool keyboard_event_available_at(uint32_t seq) {
    bool avail = false;
    preempt_disable();
    uint32_t cur = input_ring_tail;
    uint32_t skip = (seq + 1) % INPUT_EVENT_RING;
    uint32_t n = (cur + INPUT_EVENT_RING - skip) % INPUT_EVENT_RING;
    if (n < INPUT_EVENT_RING) avail = n != 0;
    preempt_enable();
    return avail;
}

bool keyboard_event_pop_at(struct sys_input_event *out, uint32_t *seq) {
    bool got = false;
    preempt_disable();
    uint32_t skip = (*seq + 1) % INPUT_EVENT_RING;
    uint32_t cur = input_ring_tail;
    uint32_t n = (cur + INPUT_EVENT_RING - skip) % INPUT_EVENT_RING;
    if (n) {
        *out = input_ring[skip];
        *seq = skip;
        got = true;
    }
    preempt_enable();
    return got;
}

void *keyboard_input_wait_chan(void) {
    return &input_wait_chan;
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static void keyboard_wait_input(void) {
    while (inb(0x64) & 0x02);
}

static void keyboard_wait_output(void) {
    while (!(inb(0x64) & 0x01));
}

static char tty_wait_chan;

static bool keyboard_buffer_push(char c) {
    if (c == '\b' && tty_canonical()) {
        size_t head = __atomic_load_n(&buffer_head, __ATOMIC_ACQUIRE);
        size_t tail = __atomic_load_n(&buffer_tail, __ATOMIC_ACQUIRE);
        if (head == tail) return false;
        size_t prev = (head + KEYBOARD_BUFFER_SIZE - 1) % KEYBOARD_BUFFER_SIZE;
        if (keyboard_buffer[prev] == '\n') return false;
        __atomic_store_n(&buffer_head, prev, __ATOMIC_RELEASE);
        return true;
    }
    size_t head = __atomic_load_n(&buffer_head, __ATOMIC_RELAXED);
    size_t tail = __atomic_load_n(&buffer_tail, __ATOMIC_ACQUIRE);
    size_t next = (head + 1) % KEYBOARD_BUFFER_SIZE;
    if (next == tail) return false;
    keyboard_buffer[head] = c;
    __atomic_store_n(&buffer_head, next, __ATOMIC_RELEASE);
    return true;
}

void *keyboard_wait_chan(void) {
    return &tty_wait_chan;
}

bool keyboard_has_input(void) {
    return buffer_head != buffer_tail;
}

bool keyboard_has_char(char c) {
    if (!c) return false;
    for (size_t i = buffer_tail; i != buffer_head; i = (i + 1) % KEYBOARD_BUFFER_SIZE)
        if (keyboard_buffer[i] == c) return true;
    return false;
}

bool keyboard_line_ready(void) {
    size_t head = __atomic_load_n(&buffer_head, __ATOMIC_ACQUIRE);
    size_t tail = __atomic_load_n(&buffer_tail, __ATOMIC_ACQUIRE);
    if ((head + 1) % KEYBOARD_BUFFER_SIZE == tail) return true;
    for (size_t i = tail; i != head; i = (i + 1) % KEYBOARD_BUFFER_SIZE) {
        if (keyboard_buffer[i] == '\n') return true;
    }
    return false;
}

static bool keyboard_buffer_pop(char *c) {
    size_t head = __atomic_load_n(&buffer_head, __ATOMIC_ACQUIRE);
    size_t tail = __atomic_load_n(&buffer_tail, __ATOMIC_RELAXED);
    if (head == tail) return false;
    *c = keyboard_buffer[tail];
    __atomic_store_n(&buffer_tail, (tail + 1) % KEYBOARD_BUFFER_SIZE, __ATOMIC_RELEASE);
    return true;
}

static const uint8_t scancode_set1[] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static const uint8_t scancode_set1_shift[] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static uint8_t scancode_to_ascii(uint8_t scancode) {
    if (scancode == 0xE0) return 0;

    if (scancode & 0x80) {
        uint8_t released = scancode & 0x7F;
        if (released == 0x2A || released == 0x36) shift_pressed = false;
        else if (released == 0x1D) ctrl_pressed = false;
        else if (released == 0x38) alt_pressed = false;
        return 0;
    }

    if (scancode == 0x2A || scancode == 0x36) { shift_pressed = true; return 0; }
    if (scancode == 0x1D) { ctrl_pressed = true; return 0; }
    if (scancode == 0x38) { alt_pressed = true; return 0; }
    if (scancode == 0x3A) { caps_lock = !caps_lock; return 0; }

    uint8_t ascii = 0;
    if (shift_pressed ^ caps_lock) {
        if (scancode < sizeof(scancode_set1_shift)) ascii = scancode_set1_shift[scancode];
    } else {
        if (scancode < sizeof(scancode_set1)) ascii = scancode_set1[scancode];
    }

    if (ctrl_pressed) {
        if (ascii >= 'a' && ascii <= 'z') ascii = (uint8_t)(ascii - 'a' + 1);
        else if (ascii >= 'A' && ascii <= 'Z') ascii = (uint8_t)(ascii - 'A' + 1);
        else if (ascii == '@') ascii = 0;
        else if (ascii == '[') ascii = 0x1B;
        else if (ascii == '\\') ascii = 0x1C;
        else if (ascii == ']') ascii = 0x1D;
        else if (ascii == '^') ascii = 0x1E;
        else if (ascii == '_') ascii = 0x1F;
    }

    return ascii;
}

static uint32_t stdin_owner = 0;

void keyboard_set_owner(uint32_t pid) {
    __atomic_store_n(&stdin_owner, pid, __ATOMIC_RELEASE);
}

uint32_t keyboard_owner(void) {
    return __atomic_load_n(&stdin_owner, __ATOMIC_ACQUIRE);
}

void keyboard_handler(struct isr_frame *frame) {
    (void)frame;
    if (!(inb(0x64) & 0x01)) return;
    uint8_t sc = inb(0x60);

    if (sc == 0xE0) {
        input_e0 = true;
        return;
    }
    {
        static bool alt_down, ctrl_down;
        bool down = !(sc & 0x80);
        uint8_t base = sc & 0x7F;
        if (base == 0x38) { alt_down = down; }
        if (base == 0x1D) { ctrl_down = down; }
        if (down && alt_down && base >= 0x3B && base <= 0x3E) {
            extern int screen_switch_global(uint32_t id);
            uint32_t target = base - 0x3B;
            if (ctrl_down && target == 0) target = 0;
            screen_switch_global(target);
            return;
        }
        uint16_t code = 0;
        if (input_e0) {
            input_e0 = false;
            static const char seq[4][4] = { "\033[A", "\033[B", "\033[D", "\033[C" };
            int idx = -1;
            switch (base) {
                case 0x48: code = 103; idx = 0; break;
                case 0x50: code = 108; idx = 1; break;
                case 0x4B: code = 105; idx = 2; break;
                case 0x4D: code = 106; idx = 3; break;
                default: break;
            }
            if (down && idx >= 0 && !tty_canonical()) {
                for (int k = 0; k < 3; k++) keyboard_deliver(seq[idx][k]);
                task_wake_chan(&tty_wait_chan);
                poll_notify();
            }
        } else {
            code = base;
        }
        if (code) keyboard_event_push(code, down ? 1 : 0);
    }

    char c = (char)scancode_to_ascii(sc);
    if (!c) return;

    int csig = tty_cc_signal(c);
    if (csig) {
        extern uint32_t gfx_owner_pid(void);
        extern uint32_t screen_active_id(void);
        if (screen_active_id()) {
            extern struct task *task_find_pid(uint32_t pid);
            extern void task_sig_check(struct task *t, struct isr_frame *frame);
            struct task *gfx = task_find_pid(gfx_owner_pid());
            if (gfx) {
                gfx->exit_code = 128 + csig;
                gfx->sig_terminate = true;
                gfx->term_signal = (uint8_t)csig;
                gfx->blocked = false;
            }
            return;
        }
        uint32_t pg = tty_fg();
        if (!pg) pg = keyboard_owner();
        if (pg) task_kill_pgrp(pg, csig);
        return;
    }

    keyboard_deliver(c);

    task_wake_chan(&tty_wait_chan);
    poll_notify();
}

static void keyboard_deliver(char c) {
    {
        extern bool gfx_active(void);
        if (gfx_active()) return;
    }
    char echo_c = 0;
    int r = tty_canon_input((uint8_t)c, &echo_c);

    if (r == 0) {
        keyboard_buffer_push(c);
        if (tty_echo() && keyboard_owner() == 0 && !kprintf_busy())
            kprintf(PRINT_SCREEN, "%c", c);
        return;
    }
    if (!tty_echo()) return;

    uint32_t out = keyboard_owner() ? PRINT_BOTH : PRINT_SCREEN;
    if (r == 1) kprintf(out, "%c", echo_c);
    else if (r == 2) kprintf(out, "\b \b");
}

bool keyboard_try_pop(char *out) {
    char c;
    while (keyboard_buffer_pop(&c)) {
        if (c) {
            *out = c;
            return true;
        }
    }
    return false;
}

void keyboard_unread(char c) {
    keyboard_buffer_push(c);
}

void keyboard_flush_input(void) {
    size_t head = __atomic_load_n(&buffer_head, __ATOMIC_ACQUIRE);
    __atomic_store_n(&buffer_tail, head, __ATOMIC_RELEASE);
}

bool keyboard_inject_char(char c) {
    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) :: "memory");
    bool kept = true;
    keyboard_deliver(c);
    task_wake_chan(&tty_wait_chan);
    poll_notify();
    if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
    return kept;
}

void keyboard_process_buffer(void) {
    if (keyboard_owner()) return;

    char c;
    while (keyboard_try_pop(&c)) {
    }
}

void keyboard_init(void) {
    keyboard_wait_input();
    outb(0x64, 0xAE);

    keyboard_wait_input();
    outb(0x64, 0x20);
    keyboard_wait_output();
    uint8_t status = inb(0x60);
    status |= 0x01;
    status &= ~0x10;
    status |= 0x40;
    keyboard_wait_input();
    outb(0x64, 0x60);
    keyboard_wait_input();
    outb(0x60, status);

    keyboard_wait_input();
    outb(0x64, 0xAE);
    keyboard_wait_input();
    outb(0x60, 0xF4);
    keyboard_wait_output();

    keyboard_wait_input();
    outb(0x64, 0xA8);
    keyboard_wait_input();
    outb(0x60, 0xF4);
    keyboard_wait_output();

    pic_clear_mask(1);

    kprintf(PRINT_SERIAL, "Keyboard: Initialized\n");
}
