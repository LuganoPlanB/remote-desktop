#ifndef WAYREMOTE_RELAY_H
#define WAYREMOTE_RELAY_H
int relay_greeting(int fd, char line[160], long long deadline);
int relay_main(int argc, char **argv);
#endif
