#ifndef WAYREMOTE_OWNER_H
#define WAYREMOTE_OWNER_H
#include <stdint.h>
int owner_main(int argc, char **argv);
int owner_ensure(int argc, char **argv);
/* Non-creating discovery: connected fd, or a negative protocol exit code. */
int owner_socket(void);
int owner_wait_stopped(const unsigned char generation[16]);
#endif
