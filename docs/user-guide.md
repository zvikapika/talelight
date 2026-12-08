# TaleLight user guide

Setting up the light, sending tales from a phone or computer, and what every tap, turn and colour means. Your web app is
at `https://<project-id>.web.app` (the Hosting site of your Firebase project, see [firebase-setup.md](firebase-setup.md)).

## At a glance

| Do this | It does |
|---|---|
| Tap the top | The night light: three warm levels, then off. |
| Hold the top for 5 seconds | Fetches new tales right now (and checks for a firmware update). |
| Turn the knob | Choose a tale. While a tale plays: the volume. |
| Press the knob | Play the tale. Press again to stop. |
| Hold the knob | The menu: pin a tale, mark it played, show the QR code. |
| A purple glow | A new tale is waiting. |

## 1. Getting started

You set it up once. You'll need your home Wi-Fi name and password, a phone, and a Google account.

1. **Charge it.** Plug a USB-C cable into the port on the back and let it charge before the first night.
2. **Press the knob.** There's no on/off switch: TaleLight sleeps by itself and wakes up when you press the knob or tap
   the top. A new light shows `Connecting...` and, as it doesn't know your Wi-Fi yet, opens its Wi-Fi setup.
3. **Connect it to Wi-Fi.** The light pulses blue and its screen shows `TaleLight Wifi Setup`, the network to join
   (`TaleLightAP-` and six letters and digits, different on every light) and its password, `12345678`. On your phone,
   join that network with that password. A setup page opens by itself (if it doesn't, open the browser and go to
   `192.168.4.1`). Tap **Configure WiFi**, choose your home network, type its password and save. The light needs a
   2.4 GHz network, and it keeps the setup network open for 5 minutes.
4. **Scan the QR code.** Once it's online, the screen shows a QR code. Scan it with your phone's camera: it opens your
   TaleLight web app. Sign in with Google and tap **Yes** to add the device. The first person to add a light becomes its
   owner, and the app asks for the light's code.
5. **Press the knob for the code.** For 3 seconds the screen shows `Activate this TaleLight with this code in the app:`
   and a 6-character code like `7KQ2-M9`, then the QR code comes back. Press the knob again to see the code again (a
   press while the code is showing goes straight back to the QR code). A code lasts 24 hours.
6. **Type the code in the app.** In the **Activate this light** box, type the code, with or without the dash, and tap
   **Activate**.
7. **Activated!** A few seconds later the light shows `Activated!` and fetches its tales, and the app says it's getting
   its tales. If the light's screen had gone dark, press the knob to wake it first. Then invite the family.

## 2. Sending tales

From any phone or computer, wherever you are. Nothing to install.

1. **Open the app** and sign in with your Google account. Your lights are listed under **My Devices**: tap one.
2. **Add a tale.** Tap **Add Tale** and write a title. The screen shows Latin letters (with accents), Greek, Cyrillic,
   Hebrew and Arabic; anything else shows as a small box.
3. **Record, or upload.** Tap **Record** and tell your story. **Pause** lets you turn a page, **Stop** ends the
   recording. Already have a recording? Pick or drop an audio file instead.
4. **Listen back, then save.** Play it back and tap **Save** when you're happy with it. The tale appears in the list as
   *Unplayed*.
5. **It's by the bed within the hour.** Every hour the light wakes up by itself, quietly and in the dark, and checks
   for new tales. Need it sooner? Hold the top for 5 seconds. A soft purple glow says a new tale is waiting, and new
   tales show in bold on the screen.

**Invite the family.** The owner can invite anyone: grandparents, aunts and uncles, the other parent. At the bottom of
the light's page, tap **Sharing** and send the link by WhatsApp, text or email, or copy it. Whoever opens it and signs
in with Google can send tales to this light. A link works for 7 days; **Revoke invite links** stops every open link. The
same panel lists the family members, and the owner can remove someone there.

**Keep the list tidy.** Each tale shows who sent it, how long it is, and Played or Unplayed (the light reports this at
its next sync). The owner can drag tales into order and, from a tale's ⋯ menu, pin it to the top, hide it, download it,
rename it or delete it. Deleting a tale erases its recording from the server right away. A hidden tale stays in the app
but leaves the light at its next sync.

**Bedtime settings.** The owner sets the brightness, the volume, when the screen goes dark (30 seconds to 30 minutes)
and when the light switches off (10 to 60 minutes). Tap **Save**: the light applies them at its next sync.

## 3. Using the light

**The touch pad** is the raised round plateau on top, inside a thin groove.

- Tap: the night light steps through three warm levels, then off. A tap while it's asleep wakes it and steps the light.
- Hold for 5 seconds: fetches new tales now, and checks for a software update. Not while a tale is playing.
- Touch and turn the knob while a tale plays: skips back or forward, 3 seconds per click.

**The knob**

- Turn: moves through the tales. Pinned tales are at the top, new ones are in bold.
- Press: plays the chosen tale. Press again to stop. Next time, that tale carries on where it stopped.
- Turn while a tale plays: the volume, 1 % per click.
- Hold for a second: the menu for the chosen tale: **Mark As Played** (or Unplayed), **Pin message** (or Unpin),
  **Show QR** and **Return**. Turn to choose, press to pick.
- Press when the screen is dark: wakes the screen.

**The screen** shows the tale titles. While a tale plays it shows a slow pattern of drifting cells (Conway's Game of
Life), and the light fills with gently changing colours. A light with no tales yet shows its QR code; a knob press shows
`Scan QR to record new Tale` and `Hold touch for 5 seconds to download tales` for a few seconds.

**What the colours mean**

| Colour | Meaning |
|---|---|
| Warm yellow | the night light |
| Gently changing colours | a tale is playing |
| A slow purple pulse | a new tale is waiting; it stops once the list is on the screen |
| Blue, green, magenta, purple, orange | fetching tales: connecting, online, checking, downloading a tale, downloading an update |
| Pulsing blue, `TaleLight Wifi Setup` on the screen | waiting for you to connect it to Wi-Fi |
| One short red flash | the battery is low: charge it |
| Amber, breathing slowly (lamp off, on USB) | charging (AudioApp 4.5 boards only, see section 4) |
| Dim steady green (lamp off, on USB) | charged |

## 4. Night light, sleep and battery

With the night light on, the screen goes dark after a while but the light stays on until nobody has touched it for the
time set in the app (10 to 60 minutes). Then it goes to sleep. With the night light off, it sleeps as soon as the screen
goes dark. A tale that's playing is never cut off. Asleep, TaleLight is dark and quiet; every hour it wakes briefly,
without light or sound, to check for new tales, and once more at 02:00.

TaleLight runs on one rechargeable 18650 cell in a compartment underneath and charges through the USB-C port on the
back. When the battery is getting low, it checks for new tales only once a night until it's charged. When it runs low,
the light gives one short red flash and goes back to sleep; when it's almost empty, it doesn't react at all. Either way:
plug it in.

**The charging light** (only on a light built on an **AudioApp 4.5** board, with **Board revision = v4.5** set in the
admin console, [firebase-setup.md §11](firebase-setup.md#set-the-lights-board-revision)). While the USB cable is
plugged in, the LED band shows the charge state; everything else works as usual and nothing changes on the screen:

- A tale playing always wins: the rainbow, no charge cue.
- A new tale waiting: the purple pulse comes next, as without the cable.
- Night light on and charging: the lamp keeps its level and breathes gently around it (one slow breath every 3.5
  seconds). Once charged it shines steadily.
- Night light off and charging: a soft amber light breathing slowly. Charged: a dim, steady green.
- On USB the light doesn't go to sleep: it stays awake with the screen off and the lamp hidden, as if asleep, and shows
  the charge state. Tap, turn or press as usual to wake it. Unplug it and it goes to sleep at once.

The light shows no battery percentage. A light on an older board (or with another Board revision set) shows none of
this; it charges the same way.

**Software updates.** Each time you hold the top for 5 seconds, the light checks for a new version after fetching the
tales (the automatic hourly and nightly checks don't). The screen shows `Firmware 3.7.63 up to date`, or
`Firmware update 3.7.63 -> 3.7.64` with a percentage and an orange sweep, then `Updated to 3.7.64` after the restart.
`Update failed` means it keeps its current version; try again later. Updates come only from your own project
([firebase-setup.md §12](firebase-setup.md#12-publish-firmware-updates-to-your-lights-ota)).

## 5. Troubleshooting

| Problem | What to do |
|---|---|
| A new tale hasn't arrived | Hold the top for 5 seconds and watch the screen. `Checking for new messages...` then `Downloading`: it's on its way. `No internet`: see the next line. `Not activated`: the light still needs its code (Getting started, steps 5-7). Also check in the app that the tale isn't hidden. |
| We changed our Wi-Fi | Hold the top for 5 seconds. When the light can't reach any network it knows, it opens its setup network (`TaleLight Wifi Setup`, pulsing blue): follow Getting started, step 3. |
| The light should forget its Wi-Fi | Next to the screen are two pinholes. With a straightened paperclip, hold the button inside one of them for 5 seconds; the right one makes the light pulse red three times (the other does nothing). The light restarts, forgets every network and shows `TaleLight Wifi Setup`. |
| The activation code doesn't work | Only the owner can activate. Wrong code: press the knob and type it again. Expired: press the knob for the new one. Too many wrong codes: wait the minutes the app shows. |
| Downloading a tale from the app fails | Some work and school networks, proxies and VPNs block Google Cloud Storage. Try mobile data or home Wi-Fi. The light isn't affected. |
| The light won't wake up | Charge it first. Then try the knob instead of the top: if the top woke it by mistake several times, or something rested on it when it fell asleep, the light ignores the top until it is woken another way. |
| Taps don't change the light while a tale plays | On purpose, so a restless hand doesn't flicker the light during a story. |
| Giving the light to someone else | In the app, the owner taps **Forget this device** at the bottom of the light's page. If others joined, one of them becomes the owner; if not, the light is free to be added again (hold the knob → **Show QR**). |
| A title shows boxes | That script isn't in the light's font. Rename the tale in the app. |
