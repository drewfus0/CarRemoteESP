#pragma once
// Copy this file to include/secrets.h and fill it in (secrets.h is git-ignored).
// See docs/PHASE1.md for where each value comes from.

// Firebase project settings -> General -> Your apps -> Web app config "apiKey".
#define FIREBASE_API_KEY "REPLACE_ME"

// Realtime Database host, without https:// or trailing slash, e.g.
// "carremote-crz-default-rtdb.asia-southeast1.firebasedatabase.app"
#define FIREBASE_DB_HOST "REPLACE_ME"

// The Email/Password user you created for the device in Firebase Authentication.
#define DEVICE_EMAIL "REPLACE_ME"
#define DEVICE_PASSWORD "REPLACE_ME"

// Database key for this car: data lives under /cars/<CAR_ID>.
#define CAR_ID "crz"

// Optional (A7): Wi-Fi networks for parked check-ins. Name, password, and whether it's "home"
// (the GPS fix is skipped there). Up to 5. Leave undefined to disable Wi-Fi.
// #define WIFI_NETWORKS { {"HomeWiFi", "password", true}, {"Work", "password", false} }
