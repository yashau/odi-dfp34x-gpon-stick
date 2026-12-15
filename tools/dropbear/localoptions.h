/* Dropbear build options for the DFP-34X-2IY3: server only, key-only login,
 * modern algorithms only, small enough for the stick's flash and RAM. */
#define DROPBEAR_SMALL_CODE 1
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_DSS 0
#define DROPBEAR_ECDSA 0
#define DROPBEAR_ECDH 0
#define DROPBEAR_RSA 1
#define DROPBEAR_ED25519 1
#define DROPBEAR_CURVE25519 1
#define DROPBEAR_AES128 1
#define DROPBEAR_AES256 0
#define DROPBEAR_3DES 0
#define DROPBEAR_CHACHA20POLY1305 1
#define DROPBEAR_ENABLE_CTR_MODE 1
#define DROPBEAR_ENABLE_GCM_MODE 0
#define DROPBEAR_SHA2_512_HMAC 0
#define DROPBEAR_SFTPSERVER 0
#define INETD_MODE 1
#define NON_INETD_MODE 1
#define DEFAULT_PATH "/usr/bin:/bin:/usr/sbin:/sbin:/etc/scripts"
#define DEFAULT_ROOT_PATH "/usr/sbin:/usr/bin:/sbin:/bin:/etc/scripts"
