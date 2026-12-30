// What the page knows: one object, so that every module sees the same.
export const state = {
  card: null,               // the answer of 'card': games, backgrounds, launcher ... of the chosen SD card
  sources: null,            // the answer of 'sources': the discs in the chosen folder of the computer
  consoles: [],             // the consoles there are boot cards for
  settings: {},             // of the app, as they were at the start
  coverShape: [176, 112],   // pixels of a cover
  screenShape: [512, 240],  // pixels of a background
  openGame: null,           // the game of the dialog
  version: 0,               // in the address of pictures: a new number makes the browser load them again
  wanted: new Set(),        // ids of jobs for games made just now, whose covers are to be found
  wantedReady: new Set(),   // ids of jobs for games made just now that are to be prepared
  preparing: [],            // jobs of the page itself: preparing.js
  refused: new Set(),       // paths of games that the patcher does not take
  watching: false,          // the jobs are being watched
  jobStates: {},            // id -> state, to notice what has ended
};
