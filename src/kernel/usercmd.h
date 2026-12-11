#ifndef USERCMD_H
#define USERCMD_H

#include "idt.h"
#include "paging.h"
#include "syscall.h"

/**
 * Searches /ETC/USERCMDS.LST for a command alias mapping.
 * Format of USERCMDS.LST:  one line per alias = "<alias> <binary_filename>"
 *   e.g.  "edit /USR/BIN/EDIT.BIN"
 * Lines starting with '#' are comments.
 *
 * If the alias is found (or if an executable matching cmd_name exists directly
 * on disk, e.g. /USR/BIN/FOO.BIN), loads the binary from disk into application RAM
 * (0x180000) and executes it as a flat 32-bit function.
 *
 * @param cmd_name  Null-terminated command name the user typed
 * @param args      Null-terminated argument string (may be empty)
 * @return          1 if the command was found and handled, 0 if not found
 */
int exec_user_command(const char* cmd_name, const char* args);

/* Load and relocate an ELF32 ET_DYN kernel module into caller-owned RAM. */
/* Environment ("NAME=value" strings) passed as envp to programs the shell
 * starts. Returns 0, or -1 if it does not fit (32 variables, 2 KiB). */
int usercmd_set_environment(const char* const* vars, int count);

int module_elf32_load(const unsigned char* file, unsigned int file_size,
                      void* load_area, unsigned int capacity);

/** Load and invoke the standalone Level 3 shell image from /BIN/SHELL.BIN. */
int exec_shell_binary(void);

/**
 * Prints all aliases currently defined in /ETC/USERCMDS.LST (called by 'help').
 */
void list_user_commands(void);

// Userland execution context helpers for SYS_EXIT and Ctrl+C abort
void usercmd_terminate(int exit_code);
/* Exit status of the last program the shell ran. */
int usercmd_last_status(void);
__attribute__((noreturn)) void usercmd_abort_from_irq(void);
__attribute__((noreturn)) void usercmd_abort_from_exception(unsigned int vector,
                                                             unsigned int eip,
                                                             unsigned int error_code,
                                                             registers_t* regs);
int usercmd_is_running(void);
int usercmd_is_app_started(void);
void usercmd_request_cancel(void);
void usercmd_request_app_abort(void);
/* A Ctrl+C style abort is waiting to be applied when the app returns to user mode. */
int usercmd_app_abort_pending(void);
/* Stops process `pid`: a forked task ends with `exit_status`; the
 * foreground program is stopped as by Ctrl+C. */
int usercmd_kill_process(unsigned int pid, int exit_status);
/* True when a blocking wait in a system call should give up (-EINTR): the
 * foreground program is being stopped, or the current task is being killed. */
int usercmd_wait_interrupted(void);
void usercmd_apply_pending_app_abort(registers_t* regs);
int usercmd_redirect_user_irq(registers_t* regs);
unsigned int usercmd_current_pid(void);
void usercmd_clone_task_context(unsigned int child_pid, paging_space_t* child_space);
void usercmd_forget_task_context(unsigned int pid);
void* usercmd_app_sbrk(int increment);
unsigned int usercmd_app_brk(unsigned int requested);
/** Reap the most recently exited foreground app; returns its pid or -1. */
int usercmd_wait(int* exit_code);

/* Dynamic shared library runtime support (dlopen/dlsym/dlclose). */
unsigned int usercmd_dlopen(const char* path, int flags);
unsigned int usercmd_dlsym(int handle, const char* symbol);
int usercmd_dlclose(int handle);
unsigned int usercmd_dl_init_next(void);
int usercmd_tls_module_info(unsigned int module_id, cykos_tls_module_info_t* info);
int usercmd_execve(const char* path, char* const argv[], char* const envp[], registers_t* regs);
unsigned int usercmd_mmap(unsigned int addr, unsigned int length, int prot, int flags);
unsigned int usercmd_map_device(unsigned int physical, unsigned int length);
int usercmd_munmap(unsigned int addr, unsigned int length);
int usercmd_mprotect(unsigned int addr, unsigned int length, unsigned int prot);
int usercmd_madvise(unsigned int addr, unsigned int length, unsigned int advice);
/* Chooses where a shared mapping of `length` bytes goes (the shared-memory
 * window of ordinary apps, the mmap window of high-address ones), honouring
 * `addr` as a hint or, with MAP_FIXED, exactly. 0 or -errno. */
int usercmd_place_shared(unsigned int addr, unsigned int length, int flags,
                         unsigned int* target_out, paging_space_t** space_out);
int usercmd_mmap_shared(unsigned int addr, unsigned int length, int flags, int id,
                        unsigned int offset, int writable);

#endif // USERCMD_H
