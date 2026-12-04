#ifndef CYKOS_INPUT_KERNEL_H
#define CYKOS_INPUT_KERNEL_H

/* /dev/input (see libc/include/cykos/input.h for the user interface). */

/* Grab state and the keyboard IRQ's route into this layer. */
int input_irq_grabbed(void);
void input_irq_push_scancode(unsigned char scancode);
/* Ctrl+Alt+Backspace: ends the grab from the IRQ and asks for the console
 * to be restored; input_take_restore_request() collects that request. */
void input_irq_emergency_release(void);
int input_take_restore_request(void);
/* Ends any grab (the console is being restored). */
void input_release_grab(void);

/* Descriptor operations; `generation` identifies the grab a descriptor
 * belongs to. */
int input_open(unsigned int* generation);
void input_ref(unsigned int generation);
void input_unref(unsigned int generation);
int input_read(unsigned int generation, void* buffer, unsigned int length, int nonblock);
int input_poll(unsigned int generation);

#endif
