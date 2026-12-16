#ifndef SSH_WAYREMOTE_DESKTOP_H
#define SSH_WAYREMOTE_DESKTOP_H
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
struct desktop;
int desktop_spawn(struct desktop *desktop, char *const argv[], pid_t *pid);
void desktop_key(struct desktop *desktop, uint32_t key, bool pressed);
void desktop_pointer_motion(struct desktop *desktop, double x, double y);
void desktop_pointer_button(struct desktop *desktop, uint32_t button, bool pressed);
void desktop_close_focused(struct desktop *desktop);
int desktop_main(int argc, char **argv);
#endif
