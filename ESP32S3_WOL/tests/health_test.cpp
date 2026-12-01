// Host tests for health_logic.h (long-term operation rules). Pure logic only.
//   g++ -std=c++11 -Wall -Wextra -o health_test.exe tests/health_test.cpp

#include "../health_logic.h"

#include <stdio.h>
#include <string.h>

static int checks = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    ++checks;                                                      \
    if (!(cond)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #cond);             \
      return 1;                                                    \
    }                                                              \
  } while (0)

static const uint32_t MIN = 60000;

static int testWifiOutage() {
  const uint32_t every = 10 * MIN, reboot = 60 * MIN;
  CHECK(wifiOutageAction(0, 0, false, every, reboot) == WIFI_ACT_NONE);
  CHECK(wifiOutageAction(10 * MIN - 1, 0, false, every, reboot) == WIFI_ACT_NONE);
  CHECK(wifiOutageAction(10 * MIN, 0, false, every, reboot) == WIFI_ACT_RESTART_STACK);
  CHECK(wifiOutageAction(10 * MIN + 5, 1, false, every, reboot) == WIFI_ACT_NONE);  // done once
  CHECK(wifiOutageAction(20 * MIN, 1, false, every, reboot) == WIFI_ACT_RESTART_STACK);
  CHECK(wifiOutageAction(60 * MIN, 5, false, every, reboot) == WIFI_ACT_REBOOT);
  CHECK(wifiOutageAction(60 * MIN, 0, true, every, reboot) == WIFI_ACT_RESTART_STACK);  // no 2nd reboot
  CHECK(wifiOutageAction(0, 0, false, 0, reboot) == WIFI_ACT_NONE);

  // Simulate a router that stays OFF for 24 hours, checked every second, including the
  // one reboot (after which the outage clock restarts from boot and the RTC flag is set).
  uint32_t restarts = 0, reboots = 0, stackThisOutage = 0;
  bool rebootTried = false;
  uint32_t outageStart = 0;
  for (uint32_t t = 0; t <= 24u * 60u * MIN; t += 1000) {
    const WifiRecoveryAction a =
        wifiOutageAction(t - outageStart, stackThisOutage, rebootTried, every, reboot);
    if (a == WIFI_ACT_RESTART_STACK) { ++restarts; ++stackThisOutage; }
    if (a == WIFI_ACT_REBOOT) {
      ++reboots;
      rebootTried = true;     // survives in RTC RAM
      outageStart = t;        // boot: outage measured from boot again
      stackThisOutage = 0;    // RAM counter reset by the reboot
    }
  }
  CHECK(reboots == 1);                         // never a reboot loop
  CHECK(restarts >= 5 + 22 * 6 - 1 && restarts <= 5 + 23 * 6 + 1);  // ~every 10 min
  return 0;
}

static int testTxPower() {
  const TxPowerPolicy p{-45, -60, 10 * MIN};
  CHECK(!txPowerShouldBeReduced(false, -13, 9 * MIN, p));          // strong but not yet stable
  CHECK(txPowerShouldBeReduced(false, -13, 10 * MIN, p));          // the measured -13 dBm case
  CHECK(!txPowerShouldBeReduced(false, -50, 60 * MIN, p));         // not strong enough
  CHECK(txPowerShouldBeReduced(true, -55, 0, p));                  // hysteresis: stay reduced
  CHECK(!txPowerShouldBeReduced(true, -61, 0, p));                 // weakened: restore
  CHECK(!txPowerShouldBeReduced(true, 0, 0, p));                   // invalid reading: full power
  CHECK(!txPowerShouldBeReduced(false, -120, 60 * MIN, p));
  // no oscillation for a signal hovering between the thresholds
  bool reduced = true;
  for (int rssi = -46; rssi >= -59; --rssi) reduced = txPowerShouldBeReduced(reduced, rssi, 0, p);
  CHECK(reduced);
  reduced = false;
  for (int rssi = -59; rssi <= -46; ++rssi) reduced = txPowerShouldBeReduced(reduced, rssi, 60 * MIN, p);
  CHECK(!reduced);
  return 0;
}

static int testLinkHealth() {
  const uint32_t suspect = 3 * MIN, every = 2 * MIN;
  {  // healthy traffic: never pings
    LinkHealth h(suspect, every, 2);
    for (uint32_t t = 0; t < 60 * MIN; t += 1000) CHECK(h.decide(true, t, 25000) == LINK_ACT_NONE);
  }
  {  // Wi-Fi down: never acts
    LinkHealth h(suspect, every, 2);
    CHECK(h.decide(false, 10 * MIN, 10 * MIN) == LINK_ACT_NONE);
  }
  {  // router never answers ICMP: no verdict, no reconnect, ever
    LinkHealth h(suspect, every, 2);
    for (int i = 0; i < 50; ++i) {
      CHECK(h.decide(true, 10 * MIN + i * every, 10 * MIN) == LINK_ACT_CHECK_GATEWAY);
      CHECK(h.onGatewayResult(false, 10 * MIN + i * every) == LINK_ACT_NONE);
    }
    CHECK(!h.gatewayPingable());
  }
  {  // WAN/Telegram outage but LAN fine: gateway answers -> never reconnect
    LinkHealth h(suspect, every, 2);
    h.notePingable(true);
    for (int i = 0; i < 50; ++i) {
      const uint32_t t = 10 * MIN + i * every;
      CHECK(h.decide(true, t, 10 * MIN) == LINK_ACT_CHECK_GATEWAY);
      CHECK(h.onGatewayResult(true, t) == LINK_ACT_NONE);
    }
  }
  {  // associated-but-dead: pingable router goes silent -> reconnect after 2 checks
    LinkHealth h(suspect, every, 2);
    h.notePingable(true);
    CHECK(h.decide(true, 5 * MIN, 4 * MIN) == LINK_ACT_CHECK_GATEWAY);
    CHECK(h.onGatewayResult(false, 5 * MIN) == LINK_ACT_NONE);
    CHECK(h.decide(true, 5 * MIN + 1000, 4 * MIN) == LINK_ACT_NONE);       // rate limited
    CHECK(h.decide(true, 7 * MIN, 6 * MIN) == LINK_ACT_CHECK_GATEWAY);
    CHECK(h.onGatewayResult(false, 7 * MIN) == LINK_ACT_FORCE_RECONNECT);
    CHECK(h.consecutiveFailures() == 0);
  }
  {  // traffic returns between failures: counter resets
    LinkHealth h(suspect, every, 2);
    h.notePingable(true);
    CHECK(h.decide(true, 5 * MIN, 4 * MIN) == LINK_ACT_CHECK_GATEWAY);
    CHECK(h.onGatewayResult(false, 5 * MIN) == LINK_ACT_NONE);
    CHECK(h.decide(true, 6 * MIN, 1000) == LINK_ACT_NONE);
    CHECK(h.consecutiveFailures() == 0);
  }
  {  // reconnect clears the check timer
    LinkHealth h(suspect, every, 2);
    h.notePingable(true);
    CHECK(h.decide(true, 5 * MIN, 4 * MIN) == LINK_ACT_CHECK_GATEWAY);
    h.onGatewayResult(false, 5 * MIN);
    h.onConnected();
    CHECK(h.consecutiveFailures() == 0);
    CHECK(h.decide(true, 5 * MIN + 1000, 4 * MIN) == LINK_ACT_CHECK_GATEWAY);
  }
  return 0;
}

static int testSoftWatchdog() {
  const uint32_t to = 300000;
  CHECK(!softWatchdogExpired(false, 999999999u, 0, to));          // not armed
  CHECK(!softWatchdogExpired(true, 1000, 1000, to));
  CHECK(!softWatchdogExpired(true, 300999, 1000, to));
  CHECK(softWatchdogExpired(true, 301000, 1000, to));
  // RACE: the watched task fed a few ms AFTER the supervisor read millis().
  CHECK(!softWatchdogExpired(true, 5000, 5003, to));
  CHECK(elapsedSinceMs(5000, 5003) == 0);
  // millis() rollover
  CHECK(!softWatchdogExpired(true, 0x00001000u, 0xFFFFF000u, to));
  CHECK(softWatchdogExpired(true, 0x00050000u, 0xFFFF0000u, to));
  CHECK(elapsedSinceMs(0x00000010u, 0xFFFFFFF0u) == 0x20u);
  return 0;
}

static int testHeapGuard() {
  HeapGuard g(20000, 15 * MIN);
  CHECK(!g.update(0, 100000));
  CHECK(!g.update(1000, 10000));                 // low starts
  CHECK(!g.update(15 * MIN, 10000));             // 15 min - 1 s
  CHECK(g.update(15 * MIN + 1000, 10000));       // sustained
  CHECK(!g.update(15 * MIN + 2000, 50000));      // recovered
  CHECK(!g.update(16 * MIN, 10000));             // a new low period starts from scratch
  CHECK(!g.update(30 * MIN, 10000));
  CHECK(g.update(31 * MIN, 10000));
  // short dips (e.g. during a TLS handshake) never trigger
  HeapGuard h(20000, 15 * MIN);
  for (uint32_t t = 0; t < 24u * 60u * MIN; t += 1000) {
    const uint32_t block = (t / 1000) % 600 < 5 ? 15000 : 90000;  // 5 s low every 10 min
    CHECK(!h.update(t, block));
  }
  return 0;
}

static int testReasonNames() {
  CHECK(strlen(appRestartReasonName(APP_RESTART_WIFI_OUTAGE)) > 0);
  CHECK(strlen(appRestartReasonName(APP_RESTART_TG_HANG)) > 0);
  CHECK(strlen(appRestartReasonName(APP_RESTART_LOW_HEAP)) > 0);
  CHECK(strlen(appRestartReasonName(APP_RESTART_NONE)) == 0);
  CHECK(strlen(appRestartReasonName(99)) == 0);
  // "restarted: <reason>" must fit the 64-byte dashboard note
  for (int r = 0; r < APP_RESTART_COUNT; ++r) CHECK(strlen(appRestartReasonName(r)) + 11 < 64);
  return 0;
}

int main() {
  struct { const char* name; int (*fn)(); } tests[] = {
      {"wifi outage escalation (24 h sim)", testWifiOutage},
      {"tx power policy", testTxPower},
      {"link health (associated-but-dead)", testLinkHealth},
      {"software watchdog (incl. race)", testSoftWatchdog},
      {"heap guard", testHeapGuard},
      {"restart reason names", testReasonNames},
  };
  int failed = 0;
  for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
    const int rc = tests[i].fn();
    printf("%-40s %s\n", tests[i].name, rc == 0 ? "PASS" : "FAIL");
    if (rc != 0) ++failed;
  }
  printf("%d assertions evaluated, %d test group(s) failed\n", checks, failed);
  return failed == 0 ? 0 : 1;
}
