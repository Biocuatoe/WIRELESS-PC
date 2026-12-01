#ifndef ESP32S3_WOL_SERIAL_PROVISION_H
#define ESP32S3_WOL_SERIAL_PROVISION_H

// Non-blocking reader for the USB-serial provisioning commands (TGPING, TGSTATUS,
// TGCLEAR, TGSET). Call from loop(). Received lines are never echoed or logged and the
// line buffer is wiped after use, because a TGSET line carries the bot token.
void serialProvisionPoll();

#endif
