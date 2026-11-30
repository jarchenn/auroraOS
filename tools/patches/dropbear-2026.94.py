"""SSH server: Aurora's changes to the pinned Dropbear 2026.94 (applied by
tools/fetch_deps.py after the archive's SHA-256 was verified; each `old`
must occur exactly once, otherwise the fetch fails).

D-SSH-3: password logins are checked by the kernel (SYS_AUTH login, the
1.3 account database with Argon2id) instead of crypt() against a hash
from /etc/shadow: Aurora's hashes never leave the kernel. The shim is
user/ports/dropbear/aurora_port.c; it gets the password's length so a
password with an embedded NUL is refused instead of checked shortened.

D-SSH-8: a command run on a pty lost its output (OpenSSH `ssh -tt host
tty` with standard input at end of file: status 0, no output):
check_close() closes the channel's write descriptor on the client's EOF or
once the child has exited, and for a pty that is the same descriptor as
the read side (the master), so output still waiting in it was dropped.
For a pty the descriptor is now closed only after the child has exited
and its output has been read; flushing mode then closes it as usual.
"""

PATCHES = [
    ("src/common-channel.c",
     """	if ((channel->recv_eof && !write_pending(channel))
		/* have a server "session" and child has exited */
		|| (channel->writefd != FD_UNINIT
			&& channel->type->check_close && close_allowed)) {""",
     """	if (((channel->recv_eof && !write_pending(channel))
		/* have a server "session" and child has exited */
		|| (channel->writefd != FD_UNINIT
			&& channel->type->check_close && close_allowed))
		/* Aurora (D-SSH-8): a pty's master is both fds; keep it until
		 * the child has exited and its output has been read */
		&& !(channel->writefd == channel->readfd && channel->readfd >= 0
			&& (!close_allowed || fd_read_pending(channel->readfd)))) {"""),
    ("src/svr-authpasswd.c",
     "\t\ttestcrypt = crypt(password, passwdcrypt);\n",
     "\t\ttestcrypt = aurora_ssh_check_password(ses.authstate.pw_name, password, passwordlen, passwdcrypt);\n"),
]
