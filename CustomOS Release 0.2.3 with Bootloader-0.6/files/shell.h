#ifndef SHELL_H
#define SHELL_H

// ============================================================================
// shell.h - the contract between the CustomOS core (kernel.c) and the kernel
// modules (mod_*.c). A module is a flat binary loaded from \System\Kernel at a
// fixed address; it starts with a MODULE_HEADER that lists its commands, and it
// reaches everything it needs through the SHELL it is handed on every call.
// ============================================================================

#include "efi.h"

#define PROMPT_MAX 40

// The one place the version number lives (about, version, systeminfo, the banner,
// and the check that every module belongs to this kernel).
#define OS_VERSION   L"0.2.3"
#define OS_BUILD     L"11/30/2026"

// Command groups shown by "help".
#define CAT_FILES  L"Files"
#define CAT_SHELL  L"Shell"
#define CAT_SYSTEM L"System"
#define CAT_TOOLS  L"Tools"

typedef struct SHELL_ SHELL;

// Services the core provides to modules. Modules never call core functions
// directly, so the two can be built and replaced independently.
typedef struct {
    void      (*port_out8)(UINT16 port, UINT8 value);
    UINT8     (*port_in8)(UINT16 port);
    UINT32    (*pci_read32)(int bus, int dev, int fn, int offset);
    int       (*history_count)(void);
    const unsigned short *(*history_get)(int index);   // 0 = oldest
    void      (*history_clear)(void);
    // The text area below the top bar: usable columns and rows.
    void      (*text_size)(int *cols, int *rows);
    // Sleeps until a key is pressed; the clock in the top bar keeps running meanwhile.
    void      (*wait_key)(EFI_INPUT_KEY *key);
    // Refreshes the top bar when a second has passed. Long-running commands call it now and then.
    void      (*tick)(void);
    // Writes the shell settings (colour, prompt, time zone) to \System\Settings\shell.cfg.
    void      (*settings_save)(SHELL *sh);
} SERVICES;

// Everything a command needs to know about the running shell.
struct SHELL_ {
    EFI_HANDLE          device;      // boot device (holds the file system)
    EFI_SYSTEM_TABLE   *st;
    unsigned long long *color;       // current text colour
    CHAR16             *cwd;         // current folder (cd changes it)
    CHAR16              prompt[PROMPT_MAX];   // text before the folder in the prompt
    EFI_TIME            startTime;   // wall-clock time when the kernel started
    BOOLEAN             haveStartTime;
    int                 tzMinutes;   // offset from UTC in minutes, used for every clock shown or set
    const SERVICES     *svc;         // services of the core
};

typedef void (*CMD_HANDLER)(SHELL *sh, int argc, CHAR16 **argv, const CHAR16 *rest);

typedef struct {
    const CHAR16 *name;
    const CHAR16 *label;       // shown as "Usage: ..."
    const CHAR16 *category;    // heading used by "help"
    const CHAR16 *details;     // first line is the one-line summary
    CMD_HANDLER   handler;
    int           minArgs;     // counted after the command name
    int           maxArgs;     // -1 = no limit
} CMD;

// ---- kernel modules --------------------------------------------------------
// Where modules are loaded and how much room each window has. Keep in sync
// with module.ld and Compile.cmd. The core itself lives at 0x100000.
#define MODULE_DIR          L"\\System\\Kernel"
#define MODULE_EXT          L".mod"
#define MODULE_WINDOW       0x80000ULL          // 512 KB per module
#define MODULE_MAX_COMMANDS 64
#define MODULE_MAGIC        0x444F4D43u         // 'C' 'M' 'O' 'D'
#define MODULE_ABI          2                   // bump when SHELL, CMD, SERVICES or this header change

#define MODULE_FILES_BASE   0x200000ULL
#define MODULE_SHELL_BASE   0x280000ULL
#define MODULE_SYSTEM_BASE  0x300000ULL
#define MODULE_TOOLS_BASE   0x380000ULL

// The first 64 bytes of every module file (placed first by module.ld).
typedef struct {
    UINT32        magic;         // MODULE_MAGIC
    UINT32        abi;           // MODULE_ABI
    UINT32        cmdSize;       // sizeof(CMD)
    UINT32        shellSize;     // sizeof(SHELL)
    const void   *base;          // address the module was linked for
    const void   *imageEnd;      // end of file data plus .bss
    const CHAR16 *name;
    const CHAR16 *version;       // must equal OS_VERSION
    const CMD    *commands;
    UINT32        count;
    UINT32        reserved;
} MODULE_HEADER;

#endif
