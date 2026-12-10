# Frond Springboard network cards

Build the Frond VisorPhone and SpringPort Wireless images with the Palm OS SDK and prc-tools.

```sh
python3 tools/springboard/build-network-cards.py --output build/springboard
```

Pass `--sdk PATH` if your SDK is elsewhere. The builder uses only the included Palm application source.

Insert `visorphone.rom` or `springport-wireless.rom` through the Springboard card control on a Visor. The card installs its app in the Palm launcher.

For data, select a PPP service with Standard Modem in Palm Preferences under Network. Set a phone number and a saved password so Palm OS can connect without prompting. Open the card app and select Connect or Join Frond. While connected, other Palm apps can use the Palm network library. Disconnect in the card app to return the serial port to the cradle.

VisorPhone's Call test line button calls a virtual line inside Frond. Hang up ends the call. The wireless card joins the virtual Frond network. Card calls and data links end when the card is ejected or the session is reopened.
