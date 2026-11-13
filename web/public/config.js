// Firebase web app config: Firebase console -> Project settings -> General -> Your apps -> Web app.
// These values identify the project; they are not secrets. Access is controlled by
// database.rules.json and the acl/ entries.
export const firebaseConfig = {
  apiKey: "AIzaSyCNlUcgNUNtjNjpPy-oX7mjs3CmJSQp_EY",
  authDomain: "carremote-crz.firebaseapp.com",
  databaseURL: "https://carremote-crz-default-rtdb.asia-southeast1.firebasedatabase.app",
  projectId: "carremote-crz",
  appId: "1:279898476243:web:6692faa5460f78b71dce26",
};

// Must match CAR_ID in firmware/include/secrets.h
export const carId = "crz";
