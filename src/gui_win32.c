#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

/* Win32's registry type macro collides with the simulator's register enum. */
#undef REG_NONE

#include "starter.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>

enum { UI_OPEN = 101, UI_STEP, UI_RESET };

typedef struct {
    SimState *sim;
    HWND output;
    HWND step;
    HWND reset;
} App;

static void append(char *buffer, size_t capacity, size_t *used, const char *format, ...)
{
    if (*used >= capacity - 1) {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(buffer + *used, capacity - *used, format, arguments);
    va_end(arguments);
    if (written >= 0) {
        size_t available = capacity - *used - 1;
        *used += (size_t)written < available ? (size_t)written : available;
    }
}

static void render(App *app)
{
    if (!app->sim) {
        SetWindowTextA(app->output, "Open examples\\arithmetic.asm to step through the starter.");
        return;
    }
    const CycleSnapshot *view = sim_snapshot(app->sim);
    char text[8192] = {0};
    size_t used = 0;
    append(text, sizeof text, &used, "Cycle %" PRIu64 "   %s\r\n\r\n",
           view->cycle, view->halted ? "Halted" : "Ready");
    append(text, sizeof text, &used, "Queue\r\n");
    for (size_t i = 0; i < view->queue_count; ++i) {
        const QueueEntryView *entry = &view->queue[i];
        const Instruction *ins = &entry->instruction;
        append(text, sizeof text, &used, "  %zu  %s R%u, R%u, #%" PRId64 "\r\n",
               entry->pc, isa_opcode_name(ins->opcode),
               (unsigned)ins->dst.index, (unsigned)ins->src[0].index, ins->immediate);
    }
    const SlotView *slot = &view->slots[0];
    if (slot->status == SLOT_FREE) {
        append(text, sizeof text, &used, "\r\nInteger station: free\r\n");
    } else {
        append(text, sizeof text, &used, "\r\nInteger station: %s, ID %" PRIu64
               ", execution cycles left %" PRIu64 "\r\n",
               isa_opcode_name(slot->opcode), slot->id, slot->execution_cycles_left);
    }
    append(text, sizeof text, &used, "\r\nEvents\r\n");
    for (size_t i = 0; i < view->event_count; ++i) {
        const CycleEvent *event = &view->events[i];
        append(text, sizeof text, &used, "  %s (PC %zu)\r\n",
               starter_event_name(event->kind), event->pc);
    }
    append(text, sizeof text, &used, "\r\nInteger registers (value / producer tag)\r\n");
    for (size_t i = 0; i < SIM_INTEGER_REGISTERS; ++i) {
        const RegisterView *reg = &view->integer[i];
        append(text, sizeof text, &used, "  R%-2zu %20" PRIu64 " / %-4" PRIu64 "%s", i,
               reg->value.as.integer_bits, reg->producer, i % 2 ? "\r\n" : "    ");
    }
    SetWindowTextA(app->output, text);
    EnableWindow(app->step, !view->halted);
    EnableWindow(app->reset, TRUE);
}

static void show_error(HWND window, const SimError *error)
{
    char text[256];
    if (error->source_line) {
        snprintf(text, sizeof text, "Line %zu: %s", error->source_line, error->message);
    } else {
        snprintf(text, sizeof text, "%s", error->message);
    }
    MessageBoxA(window, text, "Tomasulo Starter", MB_OK | MB_ICONERROR);
}

static void open_program(HWND window, App *app)
{
    char path[MAX_PATH] = {0};
    OPENFILENAMEA dialog = {
        .lStructSize = sizeof dialog, .hwndOwner = window,
        .lpstrFilter = "Assembly and text files\0*.asm;*.txt\0All files\0*.*\0",
        .lpstrFile = path, .nMaxFile = MAX_PATH,
        .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR
    };
    if (!GetOpenFileNameA(&dialog)) {
        return;
    }

    SimError error = {0};
    Program *program = program_load_file(path, &error);
    if (!program) {
        show_error(window, &error);
        return;
    }
    SimConfig config = starter_config();
    SimState *next = sim_create(&config, program, NULL, &error);
    program_destroy(program);
    if (!next) {
        show_error(window, &error);
        return;
    }
    sim_destroy(app->sim);
    app->sim = next;
    render(app);
}

static HWND create_button(HWND window, const char *label, int id, int x)
{
    return CreateWindowA("BUTTON", label, WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                         x, 8, 108, 28, window, (HMENU)(INT_PTR)id, NULL, NULL);
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    App *app = (App *)GetWindowLongPtrA(window, GWLP_USERDATA);
    switch (message) {
    case WM_CREATE: {
        const CREATESTRUCTA *create = (const CREATESTRUCTA *)lparam;
        app = create->lpCreateParams;
        SetWindowLongPtrA(window, GWLP_USERDATA, (LONG_PTR)app);
        HWND open = create_button(window, "Open assembly", UI_OPEN, 8);
        app->step = create_button(window, "Step cycle", UI_STEP, 124);
        app->reset = create_button(window, "Reset", UI_RESET, 240);
        app->output = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                                      WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
                                      ES_READONLY | ES_AUTOVSCROLL,
                                      8, 44, 1, 1, window, NULL, NULL, NULL);
        if (!open || !app->step || !app->reset || !app->output) {
            return -1;
        }
        SendMessageA(app->output, WM_SETFONT, (WPARAM)GetStockObject(ANSI_FIXED_FONT), TRUE);
        EnableWindow(app->step, FALSE);
        EnableWindow(app->reset, FALSE);
        render(app);
        return 0;
    }
    case WM_SIZE:
        if (app && app->output) {
            int width = LOWORD(lparam);
            int height = HIWORD(lparam);
            MoveWindow(app->output, 8, 44, width > 16 ? width - 16 : 1,
                       height > 52 ? height - 52 : 1, TRUE);
        }
        return 0;
    case WM_COMMAND: {
        SimError error = {0};
        switch (LOWORD(wparam)) {
        case UI_OPEN:
            open_program(window, app);
            return 0;
        case UI_STEP:
            if (app->sim) {
                if (sim_step(app->sim, &error) == SIM_STEP_ERROR) {
                    show_error(window, &error);
                    EnableWindow(app->step, FALSE);
                } else {
                    render(app);
                }
            }
            return 0;
        case UI_RESET:
            if (app->sim) {
                if (sim_reset(app->sim, &error)) {
                    render(app);
                } else {
                    show_error(window, &error);
                }
            }
            return 0;
        }
        break;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(window, message, wparam, lparam);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    (void)previous;
    (void)command_line;
    const char class_name[] = "TomasuloStarterWindow";
    WNDCLASSA window_class = {
        .lpfnWndProc = window_proc, .hInstance = instance,
        .hCursor = LoadCursor(NULL, IDC_ARROW), .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1),
        .lpszClassName = class_name
    };
    if (!RegisterClassA(&window_class)) {
        return 1;
    }
    App app = {0};
    HWND window = CreateWindowA(class_name, "Tomasulo Starter", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 760, 620,
                                NULL, NULL, instance, &app);
    if (!window) {
        return 1;
    }
    ShowWindow(window, show);
    MSG message;
    BOOL status;
    while ((status = GetMessageA(&message, NULL, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageA(&message);
    }
    sim_destroy(app.sim);
    return status < 0 ? 1 : (int)message.wParam;
}
