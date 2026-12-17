# Install GlyphexOS

You take the memory card out of your Kobo, copy it, put GlyphexOS on a card and put that card
back in. It takes about an hour, and most of that is waiting for the copy. You can undo all of it.

## Is this for you?

- **Only the Kobo Clara HD works**, model N249. Not the Clara 2E, Clara BW, Clara Colour or any
  other Kobo. The model number is in the small print on the back and under *Settings › Device
  information* of the Kobo software.
- You open the case. It is held by clips, without glue or screws.
- It is young software, made by one person for one reader. Things can go wrong, and then you are
  glad about the copy from step 2.
- Books you bought from Kobo, Kindle or with Adobe protection cannot be opened. Books without
  copy protection can.

## What you need

- A computer with Windows, macOS or Linux, and about 8 GB of free space.
- A card reader for microSD, or an adapter to SD.
- [GlyphexOS Desktop](https://github.com/GlyphexOS/desktop/releases), a small program that does the
  copying and installing.
- Recommended: **a second microSD card**, 8 GB or larger. Then the original card stays as it
  is, and going back means swapping two cards.

## 1. Take out the card

1. Switch the reader off completely: hold the power button for two seconds and let go. The screen says it is off.
2. Put it face down on something soft.
3. Push a fingernail or an old plastic card into the seam between the gray frame and the back, and
   slide along the edge. The clips open one after the other. Don't use metal, it slips and scratches.
4. The microSD card is in a socket on the board. Push it gently out of the socket.

## 2. Copy the card

Do not skip this. GlyphexOS is put together with parts that belong to your own reader: the boot
loader, the factory calibration and the waveform, which tells the screen how to move its ink. Nobody
may hand those out, so they can only come from your card.

1. Put the card into your computer. If Windows offers to format it, say no.
2. Start GlyphexOS Desktop. Windows warns about an unknown program: choose *More info*, then *Run
   anyway*. On a Mac, allow it under *System Settings › Privacy & Security*. Your computer asks for
   your password because writing to a whole card needs it.
3. Under *Card*, choose the card and press *Open*. It should say *The original Kobo software*.
4. Go to *Back up and restore* and press *Back up this card…*. This takes 5 to 15 minutes, and the file can
   become nearly as big as the card.
5. Keep that `.zip` file somewhere safe, and on more than one disk. It is your way back.

## 3. Put GlyphexOS on a card

1. If you have a second card, close the first, put it away and open the second one instead.
2. Go to *Install or update* and press *Look up the newest*.
3. If the program says *This card does not have them*, press *Use a backup…* and choose the file from step 2.
4. Press *Install, erase the card* and confirm. **Everything on this card is replaced**, so look twice
   that it is the right one.
5. When it says that GlyphexOS is on the card, take the card out.

> **Good to know.** The program only offers removable cards between 2 and 256 GB, never the disk your
> computer runs from. It has been used with many card images, but not with every card reader there is. If
> yours makes trouble, please [tell us](https://github.com/GlyphexOS/desktop/issues).

## 4. Switch it on

1. Put the card into the reader, contacts down, until it clicks. Leave the back off until you have seen
   it start.
2. Press the power button. The white light comes on. The screen flashes once to clear itself, then
   the logo appears. This first start takes longer than later ones, because the system makes room
   on the card.
3. Choose your language. The setup then asks for the light, how far to charge the battery, your name,
   a PIN if you want one, your region and Wi-Fi. You can skip most of it and change everything later.
4. Press the back on again until all clips have closed.

That was it. From now on updates come over Wi-Fi and you never have to open the case again. Continue
with [First steps](first-steps.md).

## If it does not start

| What you see | What to do |
|---|---|
| Nothing, no white light | The card is not seated well, or the battery is empty. Push the card in again, charge for half an hour, hold the power button for ten seconds, press it again. |
| The old Kobo software starts | The card was not written. Go back to step 3. |
| The white light blinks in groups | GlyphexOS runs but something failed. Three blinks: it cannot use the card. Four: it cannot use the screen. Write the card again, and if that does not help [report it](trouble.md). |
| It starts and then stops | [When something goes wrong](trouble.md) has the next steps. |

## Without GlyphexOS Desktop

On Linux you can build the image yourself and write it with a script. See
[Building](../building.md).

## Going back

Put the original card in again, or restore the backup: [Going back to the Kobo software](going-back.md).
