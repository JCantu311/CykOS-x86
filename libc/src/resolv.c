#include <resolv.h>
#include <errno.h>

int res_init(void) {
    return 0;
}

int res_query(const char* dname, int class_id, int type, unsigned char* answer, int anslen) {
    (void)dname; (void)class_id; (void)type; (void)answer; (void)anslen;
    errno = ENOSYS;
    return -1;
}

int res_search(const char* dname, int class_id, int type, unsigned char* answer, int anslen) {
    return res_query(dname, class_id, type, answer, anslen);
}

int dn_expand(const unsigned char* msg, const unsigned char* eomorig,
              const unsigned char* comp_dn, char* exp_dn, int length) {
    (void)msg; (void)eomorig; (void)comp_dn; (void)exp_dn; (void)length;
    errno = ENOSYS;
    return -1;
}

int dn_comp(const char* exp_dn, unsigned char* comp_dn, int length,
            unsigned char** dnptrs, unsigned char** lastdnptr) {
    (void)exp_dn; (void)comp_dn; (void)length; (void)dnptrs; (void)lastdnptr;
    errno = ENOSYS;
    return -1;
}
