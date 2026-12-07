# Vincenzo: creepy site

Open `index.html` in a browser (double-click works; no server needed).

```
index.html
css/style.css
js/main.js
assets/  eyes.jpg  skull.jpg  watcher.jpg  girl.jpg  smile.png  child.jpg
```

- Sound is synthesised in the browser (no audio files), including dark-room reverb, ambient events, keyring patrols, and PA intercom static. Toggle via the `SND` wall switch (bottom right) or after "Enter in the dark".
- The `LGT` wall switch (bottom right) powers a failing fluorescent tube light with ballast buzz, starter flickers, and hidden wall markings—turn it off when the patrolling footsteps and keyring clinks approach.
- Clicking empty dark space, scrolling fast, copying text, or switching tabs triggers interactive surprises.
- Fonts (IM Fell English, Rock Salt) load from Google Fonts. Offline it falls back to Georgia.
- To swap a picture, replace the file in `assets/` and keep the name.
- Hidden message: `strings assets/watcher.jpg | tail -3`.
