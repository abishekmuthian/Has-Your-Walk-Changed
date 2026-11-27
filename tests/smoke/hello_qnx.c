/* Smoke test for the QNX target: proves a cross-built binary runs on the image and
 * that native message passing works (a pulse sent to our own channel and received). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/neutrino.h>
#include <sys/utsname.h>

int main(void) {
    struct utsname u;
    uname(&u);
    printf("hello from %s %s (%s) on %s\n", u.sysname, u.release, u.machine, u.nodename);

    int chid = ChannelCreate(0);
    if (chid == -1) { perror("ChannelCreate"); return EXIT_FAILURE; }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { perror("ConnectAttach"); return EXIT_FAILURE; }
    if (MsgSendPulse(coid, -1, _PULSE_CODE_MINAVAIL, 42) == -1) { perror("MsgSendPulse"); return EXIT_FAILURE; }

    struct _pulse p;
    memset(&p, 0, sizeof p);
    if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) { perror("MsgReceivePulse"); return EXIT_FAILURE; }
    printf("pulse received: code=%d value=%d\n", p.code, p.value.sival_int);
    return (p.value.sival_int == 42) ? EXIT_SUCCESS : EXIT_FAILURE;
}
