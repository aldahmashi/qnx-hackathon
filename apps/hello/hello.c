#include <stdio.h>
#include <sys/utsname.h>

int main(void)
{
    struct utsname u;

    printf("Hello from QNX!\n");

    if (uname(&u) == 0) {
        printf("OS:       %s %s\n", u.sysname, u.release);
        printf("Machine:  %s\n", u.machine);
        printf("Hostname: %s\n", u.nodename);
    }

    return 0;
}
