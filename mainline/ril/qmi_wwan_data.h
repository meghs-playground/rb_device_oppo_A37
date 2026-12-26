// SPDX-License-Identifier: Apache-2.0
#ifndef QMI_WWAN_DATA_H
#define QMI_WWAN_DATA_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct qmi_data_session {
    bool active;
    char ifname[16];
    char type[16];
    char addresses[192];
    char dnses[192];
    char gateways[128];
    int mtu;
};

int qmi_data_setup(const char *apn, const char *pdp_type, struct qmi_data_session *out);
int qmi_data_teardown(void);
void qmi_data_get_session(struct qmi_data_session *out);

#ifdef __cplusplus
}
#endif

#endif /* QMI_WWAN_DATA_H */
