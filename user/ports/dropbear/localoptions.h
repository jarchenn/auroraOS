/* Dropbear options for Aurora (1.5: D-1.5-10; SSH server: D-SSH-1..6).
 * Overrides default_options.h. Built: dropbear (server), dbclient,
 * dropbearkey, scp, dbselftest. */
#ifndef AURORA_DROPBEAR_LOCALOPTIONS_H
#define AURORA_DROPBEAR_LOCALOPTIONS_H

/* Server. Passwords are checked by the kernel (SYS_AUTH login: Argon2id,
 * rate limit, audit log) through aurora_ssh_check_password(), not crypt()
 * (D-SSH-3). The session process drops to the user right after
 * authentication (D-SSH-5). Host keys live in a root-only directory on the
 * data disk; /system is read-only and there is no /etc. */
#define DROPBEAR_SVR_PASSWORD_AUTH 1
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_DROP_PRIVS 1
#define INETD_MODE 0
#define DO_MOTD 0
#define DROPBEAR_SFTPSERVER 0
#define COMPAT_USER_SHELLS "/system/bin/sh"
#define ED25519_PRIV_FILENAME "/home/.system/ssh/dropbear_ed25519_host_key"
#define ECDSA_PRIV_FILENAME "/home/.system/ssh/dropbear_ecdsa_host_key"
#define RSA_PRIV_FILENAME "/home/.system/ssh/dropbear_rsa_host_key"
#define DSS_PRIV_FILENAME "/home/.system/ssh/dropbear_dss_host_key"
#define DROPBEAR_PIDFILE "/home/.system/ssh/dropbear.pid"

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
