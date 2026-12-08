#ifndef _RESOLV_H
#define _RESOLV_H

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/nameser.h>

#define MAXNS       3
#define MAXDFLSRCH  3
#define MAXDNSRCH   6

struct __res_state {
    int retrans;
    int retry;
    unsigned long options;
    int nscount;
    struct sockaddr_in nsaddr_list[MAXNS];
    unsigned short id;
};

typedef struct __res_state* res_state;

int res_init(void);
int res_query(const char* dname, int class_id, int type, unsigned char* answer, int anslen);
int res_search(const char* dname, int class_id, int type, unsigned char* answer, int anslen);
int dn_expand(const unsigned char* msg, const unsigned char* eomorig,
              const unsigned char* comp_dn, char* exp_dn, int length);
int dn_comp(const char* exp_dn, unsigned char* comp_dn, int length,
            unsigned char** dnptrs, unsigned char** lastdnptr);

#ifdef __cplusplus
}
#endif

#endif /* _RESOLV_H */
