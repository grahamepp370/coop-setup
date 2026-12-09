# Calibrating the scale (and checking the probes)

Do this once, on the finished platform, **before** the hive goes on it. Do it in the garage
or at the bee yard, wherever is easier, as long as the platform is level. The calibration is
saved in the XIAO's flash: it survives battery changes and reflashing the firmware (unless you
pick "Erase All Flash" when uploading).

## What you need

- A laptop with the Arduino IDE, the USB-C cable.
- A **known weight of 20 to 50 kg**. The more accurate, the better the scale. Ideas:
  - Two 20 L water jugs, filled and weighed on a good scale (water is 1 kg per litre, plus the jug).
  - Bags of feed, salt or concrete weighed at the farm store.
  - Gym plates, which are marked.

## Steps

1. **Platform empty.** The top board on, nothing on it.
2. Plug the node into the laptop. In the Arduino IDE open **Tools > Serial Monitor**, set **115200 baud** and **New Line**.
3. Press **RESET** on the XIAO (the little button next to the USB). Within 10 seconds type `m` and Enter. The setup menu appears.
4. `probes`: it should say **2 probe(s) found**. Hold one probe in your hand, run `probes` again and see which number goes up. Label that probe.
5. `watch`: weight numbers scroll every second. Press on each corner of the platform: the raw number must change for every corner. If one corner does nothing, check that cell's wires. Press any key to stop.
6. `tare`: sets zero. Nothing on the platform, nobody leaning on it.
7. Put the known weight **in the middle** of the platform. Type `cal` and the weight in kg, for example `cal 40.2`. It answers with the counts per kg and what it now reads.
8. **Corner test.** `watch` again, then move the weight to each corner in turn. All four corners should read within about 1% (±0.4 kg of 40 kg). A corner far off means that cell is binding on the frame, isn't level, or is wired badly.
9. Take the weight off. It should come back to within about 0.1 kg of zero. If not, `tare` again and repeat from step 7.
10. `send`: measures and sends to the hub. It says which channel the hub answered on. If it says the hub did not answer, see the troubleshooting list in the README.
11. `exit`: the node starts its normal cycle (reading, then sleep).

## After the hive goes on

The app shows the **whole hive**: boxes, frames, bees, honey, lid. That's what beekeepers
normally track: day-to-day change is nectar flow, honey being eaten in winter, or a swarm.

Worth writing down the weight of the empty equipment (boxes, frames, lid) once, so you can
tell how much is bees and stores.

If the scale ever needs re-zeroing with the hive on (say, after moving it to a new stand)
and you know what the hive weighs right now, use `setkg 63.5` (your number). That keeps the
calibration and only moves the zero.

## What normal looks like

- **Day/night wobble** of 0.2 to 0.5 kg is normal: load cells and wood move with temperature,
  and foragers leave in the morning and come back in the evening. That is why the app compares
  weights from the same time of day ("Since yesterday", "7 days").
- **Nectar flow:** steady rises of 0.5 to several kg a day.
- **Swarm:** a sudden drop of 1.5 to 3 kg in the middle of a warm day. The app puts up a banner
  for any drop of 1.5 kg or more between two weighings. Inspections and harvests set it off too.
- **Winter:** a slow decline as stores are eaten (roughly 2 to 5 kg a month), plus snow.
