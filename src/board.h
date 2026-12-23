// Pinbelegung der CleverCoffee-Platine und Aufteilung der Tasks.
#pragma once

#include "driver/gpio.h"

namespace silvia::board {

constexpr gpio_num_t kHeater = GPIO_NUM_2;
constexpr gpio_num_t kPump = GPIO_NUM_27;
constexpr gpio_num_t kValve = GPIO_NUM_17;
constexpr gpio_num_t kBrewSwitch = GPIO_NUM_34;
constexpr gpio_num_t kSteamSwitch = GPIO_NUM_35;
constexpr gpio_num_t kPowerSwitch = GPIO_NUM_39;
constexpr gpio_num_t kTempSensor = GPIO_NUM_16;
constexpr gpio_num_t kI2cSda = GPIO_NUM_21;
constexpr gpio_num_t kI2cScl = GPIO_NUM_22;

constexpr int kNetCore = 0;
constexpr int kControlCore = 1;

constexpr int kPrioOutputs = 23;
constexpr int kPrioControl = 20;
constexpr int kPrioSensor = 18;
constexpr int kPrioHttpd = 5;
constexpr int kPrioNetwork = 4;
constexpr int kPrioStore = 2;
constexpr int kPrioDisplay = 1;

} // namespace silvia::board
