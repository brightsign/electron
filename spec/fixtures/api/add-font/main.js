const { app, BrowserWindow } = require('electron');

const path = require('node:path');

// Without this the font service remembers that a family failed to match, and
// a font added afterwards is never found.
app.commandLine.appendSwitch('disable-font-family-matching-cache');
app.on('window-all-closed', () => {});

// Ahem draws every glyph as a square of 1em, which the fallback font doesn't.
async function isAhemAvailable () {
  const w = new BrowserWindow({ show: false });
  await w.loadFile(path.join(__dirname, '..', '..', 'pages', 'blank.html'));
  const available = await w.webContents.executeJavaScript(`(() => {
    const context = document.createElement('canvas').getContext('2d');
    context.font = '100px Ahem, monospace';
    return Math.round(context.measureText('x').width) === 100;
  })()`);
  w.destroy();
  return available;
}

app.whenReady().then(async () => {
  const before = await isAhemAvailable();
  const added = app.addFont(path.join(__dirname, '..', '..', 'fonts', 'Ahem.ttf'));
  const after = await isAhemAvailable();
  const missing = app.addFont(path.join(__dirname, 'missing.ttf'));
  process.stdout.write(JSON.stringify({ before, added, after, missing }));
  app.quit();
});
