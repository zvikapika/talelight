// The one copy of the CA bundle -- see tls_ca.h.
#include "tls_ca.h"
#include "ca_bundle.h"

const uint8_t* const TLS_CA_BUNDLE = CA_BUNDLE;
const size_t TLS_CA_BUNDLE_LEN = CA_BUNDLE_LEN;
