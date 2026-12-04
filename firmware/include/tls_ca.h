#pragma once
// TLS trust for every HTTPS connection the firmware makes (FW 3.7.21): the
// x509 CA bundle generated into ca_bundle.h (firmware/scripts/gen_ca_bundle.py,
// Google's recommended roots + GlobalSign Root CA R1). One definition in
// src/tls_ca.cpp so the 8 KB array exists once in flash.
#include <stddef.h>
#include <stdint.h>

extern const uint8_t* const TLS_CA_BUNDLE;
extern const size_t TLS_CA_BUNDLE_LEN;
