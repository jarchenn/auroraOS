/* 1.5: Dropbear options for Aurora (D-1.5-10). Overrides default_options.h.
 * Only the client (dbclient) and dropbearkey are built. */
#ifndef AURORA_DROPBEAR_LOCALOPTIONS_H
#define AURORA_DROPBEAR_LOCALOPTIONS_H

/* No server in this release: password login on the server side would need
 * crypt(). The public-key option must stay on for sysoptions.h's checks. */
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_DROP_PRIVS 0 /* would need setresgid() */

/* Features that need AF_UNIX sockets, helpers or files Aurora lacks. */
#define DROPBEAR_CLI_AGENTFWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_CLI_PROXYCMD 0
#define DROPBEAR_CLI_NETCAT 0
#define DROPBEAR_CLI_LOCALTCPFWD 0
#define DROPBEAR_CLI_REMOTETCPFWD 0
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SK_KEYS 0
#define DROPBEAR_USE_SSH_CONFIG 0

/* Key exchange: curve25519, ECDH (NIST P-256/384/521) and DH group 14
 * (SHA-256). The post-quantum hybrids are left out of this first port. */
#define DROPBEAR_SNTRUP761 0
#define DROPBEAR_MLKEM768 0

/* DROPBEAR_PASSWORD in the environment supplies the password (used by the
 * automated tests); otherwise dbclient prompts on /dev/tty. */
#define DROPBEAR_USE_PASSWORD_ENV 1

#define DROPBEAR_PATH_SSH_PROGRAM "/system/bin/dbclient"
#define DEFAULT_PATH "/system/bin"
#define DEFAULT_ROOT_PATH "/system/bin"
#define DROPBEAR_DEFAULT_CLI_AUTHKEY "~/.ssh/id_dropbear"

#endif
