#pragma once

#include <Arduino.h>

void enterEngineeringMenu();
void printEngineeringMenu();
void handleEngineeringMenu(String command);

// Сервисные команды «svc …» — то же, что пункты инженерного меню, но одной строкой
// (для раздела «Сервис» веба). true — команда распознана.
bool engineeringServiceCommand(const String& lowerCmd);
