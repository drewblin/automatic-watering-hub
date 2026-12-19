#include "AutomaticWatering.hpp"

#include <Arduino.h>
#include <cmath>
#include <ctime>
#include <Preferences.h>
#include "Logging/Logger.hpp"

namespace
{
constexpr char STORAGE_NAMESPACE[] = "autoWatering";
constexpr char LAST_WATERED_VALVE_PIN_KEY[] = "lastValvePin";
}

AutomaticWatering::AutomaticWatering(WaterHub &waterHub, const SettingsSnapshot &settings, const Clock &clock)
    : waterHub_(waterHub), settings_(settings), clock_(clock)
{
    // Treat every zone as just closed at startup, so automatic watering waits
    // zoneWateringRetryDelaySeconds after a restart. The real last-closed time
    // is not kept across restarts, and a valve that resets the controller
    // (for example by a power dip) must not cause a fast open/reset loop.
    valveLastClosedTimeMs_.resize(waterHub_.getValves().size(), millis());
    restoreNextValveIndex();
}

void AutomaticWatering::loop()
{
    const uint32_t currentTimeMs = millis();

    closeActiveValveIfNeeded(currentTimeMs);

    if (activeValve_ != nullptr || !canStartWateringNow())
    {
        return;
    }

    openNextDryValve(currentTimeMs);
}

void AutomaticWatering::closeActiveValveIfNeeded(uint32_t currentTimeMs)
{
    if (activeValve_ == nullptr)
    {
        return;
    }

    if (mustStopWatering(activeValve_))
    {
        closeActiveValve(currentTimeMs, "humidity is above stop threshold");
        return;
    }

    if (!canStartWateringNow())
    {
        closeActiveValve(currentTimeMs, "watering window elapsed");
        return;
    }

    const uint32_t elapsedSeconds = (currentTimeMs - activeValveOpenedTimeMs_) / 1000;
    if (elapsedSeconds >= settings_.globalSettings.zoneWateringDurationSeconds)
    {
        closeActiveValve(currentTimeMs, "watering duration elapsed");
    }
}

void AutomaticWatering::openNextDryValve(uint32_t currentTimeMs)
{
    const auto &valves = waterHub_.getValves();
    if (valves.empty())
    {
        return;
    }

    for (size_t offset = 0; offset < valves.size(); ++offset)
    {
        const size_t valveIndex = (nextValveIndex_ + offset) % valves.size();
        Valve *valve = valves[valveIndex].get();
        if (!needsWatering(valve) || !hasDelayElapsed(valveIndex, currentTimeMs))
        {
            continue;
        }

        // Save before opening: a valve that resets the controller (power dip)
        // must not keep the queue stuck on itself after the restart.
        saveLastWateredValvePin(valve->getPin());
        waterHub_.openValve(*valve);
        activeValve_ = valve;
        activeValveIndex_ = valveIndex;
        activeValveOpenedTimeMs_ = currentTimeMs;

        Logger::i("AutomaticWatering", "Opened valve pin %u", valve->getPin());
        return;
    }
}

void AutomaticWatering::closeActiveValve(uint32_t currentTimeMs, const char *reason)
{
    if (activeValve_ == nullptr)
    {
        return;
    }

    waterHub_.closeValve(*activeValve_);
    Logger::i("AutomaticWatering", "Closed valve pin %u: %s", activeValve_->getPin(), reason);

    if (activeValveIndex_ < valveLastClosedTimeMs_.size())
    {
        valveLastClosedTimeMs_[activeValveIndex_] = currentTimeMs;
    }

    nextValveIndex_ = activeValveIndex_ + 1;
    if (nextValveIndex_ >= waterHub_.getValves().size())
    {
        nextValveIndex_ = 0;
    }

    activeValve_ = nullptr;
}

bool AutomaticWatering::canStartWateringNow() const
{
    if (settings_.globalSettings.wateringStartMode.getValue() == WateringStartMode::Value::Immediately)
    {
        return true;
    }

    const std::optional<TimeOfDay> windowStartTime =
        settings_.globalSettings.wateringStartMode.getWateringWindowStartTime();
    const std::optional<TimeOfDay> windowEndTime =
        settings_.globalSettings.wateringStartMode.getWateringWindowEndTime();
    const std::optional<std::time_t> now = clock_.now();
    if (!windowStartTime.has_value() || !windowEndTime.has_value() || !now.has_value())
    {
        return false;
    }

    std::tm localTime;
    if (localtime_r(&now.value(), &localTime) == nullptr)
    {
        return false;
    }

    const int currentMinutes = localTime.tm_hour * 60 + localTime.tm_min;
    const int startMinutes = windowStartTime->hour * 60 + windowStartTime->minute;
    const int endMinutes = windowEndTime->hour * 60 + windowEndTime->minute;
    if (startMinutes <= endMinutes)
    {
        return currentMinutes >= startMinutes && currentMinutes <= endMinutes;
    }

    return currentMinutes >= startMinutes || currentMinutes <= endMinutes;
}

bool AutomaticWatering::hasDelayElapsed(size_t valveIndex, uint32_t currentTimeMs) const
{
    if (valveIndex >= valveLastClosedTimeMs_.size())
    {
        return true;
    }

    const uint32_t elapsedSeconds = (currentTimeMs - valveLastClosedTimeMs_[valveIndex]) / 1000;
    return elapsedSeconds >= settings_.globalSettings.zoneWateringRetryDelaySeconds;
}

bool AutomaticWatering::needsWatering(const Valve *valve) const
{
    const SoilSensor *sensor = waterHub_.getSoilSensorForValve(valve);
    if (sensor == nullptr)
    {
        return false;
    }

    const float humidity = sensor->getLastReadHumidity();
    return !std::isnan(humidity) &&
           humidity < settings_.globalSettings.startWateringBelowHumidityPercent;
}

bool AutomaticWatering::mustStopWatering(const Valve *valve) const
{
    const SoilSensor *sensor = waterHub_.getSoilSensorForValve(valve);
    if (sensor == nullptr)
    {
        return false;
    }

    const float humidity = sensor->getLastReadHumidity();
    return !std::isnan(humidity) &&
           humidity > settings_.globalSettings.stopWateringAboveHumidityPercent;
}

void AutomaticWatering::restoreNextValveIndex()
{
    Preferences preferences;
    if (!preferences.begin(STORAGE_NAMESPACE, false))
    {
        Logger::e("AutomaticWatering", "Failed to open storage to restore last watered valve");
        return;
    }

    const bool hasLastWateredValvePin = preferences.isKey(LAST_WATERED_VALVE_PIN_KEY);
    const uint8_t lastWateredValvePin = preferences.getUChar(LAST_WATERED_VALVE_PIN_KEY, 0);
    preferences.end();

    if (!hasLastWateredValvePin)
    {
        return;
    }

    const auto &valves = waterHub_.getValves();
    for (size_t i = 0; i < valves.size(); ++i)
    {
        if (valves[i]->getPin() == lastWateredValvePin)
        {
            nextValveIndex_ = (i + 1) % valves.size();
            return;
        }
    }
}

void AutomaticWatering::saveLastWateredValvePin(uint8_t pin)
{
    Preferences preferences;
    if (!preferences.begin(STORAGE_NAMESPACE, false))
    {
        Logger::e("AutomaticWatering", "Failed to open storage to save last watered valve");
        return;
    }

    if (!preferences.isKey(LAST_WATERED_VALVE_PIN_KEY) ||
        preferences.getUChar(LAST_WATERED_VALVE_PIN_KEY, 0) != pin)
    {
        if (preferences.putUChar(LAST_WATERED_VALVE_PIN_KEY, pin) == 0)
        {
            Logger::e("AutomaticWatering", "Failed to save last watered valve pin %u", pin);
        }
    }

    preferences.end();
}
