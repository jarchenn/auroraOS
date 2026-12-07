#ifndef AURORA_INPUT_DEV_H
#define AURORA_INPUT_DEV_H
#include "types.h"

/* /dev/input (0.7): see abi/aurora_abi.h for the record layout. */
struct file;
struct process;

void input_dev_wake(void); /* IRQ context: new bytes queued */
void input_dev_resume(void); /* 1.4: decoders reset after S3 */
struct file *input_dev_open(int *err);
void input_dev_close(struct file *f);
long input_dev_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long input_dev_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg);
int input_dev_poll(struct file *f, int events);
/* 0.8e: USB HID devices queue ready-made records (task context). */
struct aurora_input_event;
void input_usb_event(const struct aurora_input_event *e);
/* 1.7: takes one queued USB record (the boot passphrase prompt, before
 * the display server owns /dev/input). */
bool input_usb_take(struct aurora_input_event *e);
/* 2.1: registers /dev/inputinject (user-space input drivers). */
void input_inject_init(void);
/* OSK: a physical key was seen (counted for AURORA_INPUT_KEYS_SEEN).
 * drain() counts its key records itself; the boot passphrase prompt,
 * which reads the rings directly, calls this. */
void input_note_key(void);

#endif
