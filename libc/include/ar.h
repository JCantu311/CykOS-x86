#ifndef _AR_H
#define _AR_H

/* Layout of the common ("System V"/GNU) ar archive format. */

#define ARMAG  "!<arch>\n"   /* archive magic string */
#define SARMAG 8             /* length of ARMAG */
#define ARFMAG "`\n"         /* ar_fmag of every member header */

struct ar_hdr {
    char ar_name[16];  /* member name, '/'-terminated in the GNU variant */
    char ar_date[12];  /* modification time, decimal */
    char ar_uid[6];    /* owner, decimal */
    char ar_gid[6];    /* group, decimal */
    char ar_mode[8];   /* mode, octal */
    char ar_size[10];  /* member size in bytes, decimal */
    char ar_fmag[2];   /* ARFMAG */
};

#endif /* _AR_H */
