#ifndef CHIBI_DRIVER_H
#define CHIBI_DRIVER_H

#include <stdio.h>

int driver_run(FILE *out, FILE *err, int argc, char **argv, bool ends);

#endif
