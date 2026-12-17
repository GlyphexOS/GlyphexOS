# Apps and the App Store

GlyphexOS brings a home screen, a reading app, the App Store and the setup. Everything else you choose yourself.

## Install

Open *Apps › App Store*. Tap an app to read what it does, what it needs and what has changed in it, then
*Get*. To take several at once, press *Choose several*. While they load you see each one with its progress; you can
leave the store and they go on.

Hold an app on the *Apps* page to put it into a folder or remove it. *Settings › Storage* shows how
much space each one uses, and can reset an app that has got stuck.

## Update

*App Store › Updates* lists new versions with what is new in them. *Update all* does them in a row. The whole
history of an app is on its page under *All versions*. If you would rather not think about it: *Settings › Updates ›
App updates* installs them by itself.

## Other sources

Anyone can offer apps. Under *App Store › Sources* you add the address of their
repository, for example `name/repository` on GitHub. Those apps are not looked at by us, and an app can do
whatever the built-in ones can. Add only what you trust.

Single apps are `.gxa` files. Copy one into `Apps` in your home folder and it is there.

## What we do not do

There is no account, no advertising and no statistics, in the system and in our apps. The store downloads a
list from GitHub, and GitHub sees your address when it does, as any website would. The
[policies](https://github.com/GlyphexOS/apps/blob/main/POLICIES.md) say what is allowed into the store.

**Manga Downloads** comes without any sources. Which sites you may use depends on where you live
and on who owns the manga. The app explains how to add an extension repository yourself.

## Make one

An app is some Lua and an icon. [Making an app](https://github.com/GlyphexOS/apps/blob/main/docs/making-an-app.md)
takes you from nothing to something that runs.
