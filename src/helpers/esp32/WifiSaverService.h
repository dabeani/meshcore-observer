#pragma once
// LOCAL ADDITION (not in upstream): hardware side of helpers/WifiSaver.h. Hooks: NetworkLink.cpp
// (connection, power), WebConfigServer (route, firmware upload), MyMesh (commands, file).
#include <stddef.h>
#include <stdint.h>
namespace fs { class FS; }

namespace WifiSaverService {
void begin(fs::FS* fs);                  // reads the switch, /wifi.autosave
bool enabled();
bool setEnabled(bool on);                // false: could not be saved

// Connection hooks, any task.
void onStarted();                        // station started or about to connect: channel width
void onConnected();
void onDisconnected(uint8_t reason);
bool tick(uint32_t now, bool connected); // MQTT task, often; true: apply the power settings again
void busy();                             // firmware upload runs: stay awake

// What to give the driver instead of the stored settings.
int psMode(int stored_mode);
int8_t capPower(int8_t requested_qdbm);

int format(char* out, size_t max);       // one line for `get wifi.autosave`
int json(char* out, size_t max);         // GET /api/wifi-power
}
