#include <memory>
#include "AutomaticWatering/AutomaticWatering.hpp"
#include "ApiBluetooth/ApiServerBluetoothBuilder.hpp"
#include "ApiWifi/ApiServerWifiBuilder.hpp"
#include "Clock/Clock.hpp"
#include "Connectivity/OtaUpdateService.hpp"
#include "Connectivity/WifiConnection.hpp"
#include "Hub/WaterHubBuilder.hpp"
#include "Hypervisor/Hypervisor.hpp"
#include "Logging/Logger.hpp"
#include "Modbus/ModbusSensorPower.hpp"
#include "Setting/Settings.hpp"

Clock systemClock;
ModbusMaster modbusNode;
ModbusSensorPower modbusSensorPower(4);

WaterHubBuilder waterHubBuilder(modbusNode, Serial2, modbusSensorPower);
Settings settings;
std::unique_ptr<WifiConnection> wifiConnection;
std::unique_ptr<OtaUpdateService> otaUpdateService;
std::unique_ptr<WaterHub> waterHub;
std::unique_ptr<Hypervisor> hypervisor;
std::unique_ptr<AutomaticWatering> automaticWatering;
std::unique_ptr<ApiServerBluetooth> apiServerBluetooth;
std::unique_ptr<ApiServerWifi> apiServerWifi;

void setup() {
    Serial.begin(9600);
    modbusSensorPower.begin();

    Serial2.begin(9600, SERIAL_8N1, 17, 16);

    settings.begin();
    SettingsSnapshot settingsSnapshot = settings.get();
    modbusSensorPower.configureWarmup(settingsSnapshot.globalSettings.modbusWarmupMs);

    Logger::begin(settingsSnapshot.remoteLogUrl, settingsSnapshot.remoteLogToken);

    ApiServerBluetoothBuilder apiServerBluetoothBuilder(settingsSnapshot, settings);
    apiServerBluetooth = apiServerBluetoothBuilder.build();

    wifiConnection = std::make_unique<WifiConnection>(settingsSnapshot.wifiSettings,
                                                      settingsSnapshot.deviceHostname);
    wifiConnection->begin();

    otaUpdateService = std::make_unique<OtaUpdateService>(settingsSnapshot.apiAccessToken,
                                                          settingsSnapshot.deviceHostname);
    otaUpdateService->begin();

    systemClock.begin();

    ApiServerWifiBuilder apiServerWifiBuilder(modbusNode, Serial2, modbusSensorPower,
                                              settingsSnapshot, settings, systemClock);
    apiServerWifi = apiServerWifiBuilder.build();

    waterHub = std::make_unique<WaterHub>(waterHubBuilder.build(settingsSnapshot));
    hypervisor = std::make_unique<Hypervisor>(settingsSnapshot, *waterHub);
    automaticWatering =
        std::make_unique<AutomaticWatering>(*waterHub, settingsSnapshot, systemClock);

    apiServerWifiBuilder.enableWaterHubRoutes(*apiServerWifi, *waterHub);

    hypervisor->begin();

    apiServerBluetooth->begin();
    apiServerWifi->begin();

    Serial.println();
    Serial.print("Hostname: ");
    Serial.println(settingsSnapshot.deviceHostname.c_str());
    Serial.print("WiFi SSID: ");
    Serial.println(settingsSnapshot.wifiSettings.ssid.c_str());
    Serial.print("API access token: ");
    Serial.println(settingsSnapshot.apiAccessToken.c_str());
}

void loop() {
    wifiConnection->loop();
    systemClock.loop();
    apiServerBluetooth->loop();
    otaUpdateService->loop();

    if (waterHub != nullptr) {
        waterHub->loop();
        automaticWatering->loop();
        hypervisor->loop();
    }

    delay(50);
}
