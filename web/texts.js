// Every text the page itself says. Sentences about a file come from the engine.
// {name} is filled in by the page and must stay as it is in a translation.
export const T = {
  lead: 'Recovers video and sound from broken files.',
  licence: 'Licenses and source code',
  local: 'This tool does not upload or download any data, everything stays local.',
  private: 'The original is not changed.',

  // file and options
  choose: 'Choose broken file',
  orDrop: 'or drop it here',
  want: 'Recover',
  wants: { '': 'Video and sound', videoOnly: 'Only the video', soundOnly: 'Only the sound' },
  container: 'Save as',
  sameKind: 'Same as the input',
  chooseKind: 'Please choose',
  kinds: { mp4: 'MP4', mov: 'MOV', mkv: 'MKV' },
  expert: 'Only if the automatic recovery failed',
  expertHelp: 'Leave these on automatic at first. If the result is wrong, fill in only what you know for certain: wrong values can spoil it.',
  codec: 'Codec',
  size: 'Picture size',
  fps: 'Pictures per second',
  tracks: 'Sound tracks',
  channels: 'Channels per track',
  tips: { tracks: 'Separate recordings side by side, such as two microphones or languages', channels: '1 is mono, 2 is stereo' },
  rate: 'Sample rate (Hz)',
  set: 'Decoder settings',
  reference: 'Working file, same camera',
  auto: 'automatic',
  go: 'Recover',
  goSave: 'Recover and save as…',
  newNameOnly: 'The save dialog hides your broken file. Never choose to replace it: that destroys it.',

  // notices
  bad: 'I cannot read “{value}” in “{field}”. It should look like {example}.',
  needKind: 'The name {name} does not say what kind of file it is. Please choose what to save it as.',
  onlyOne: 'I take one file at a time: {name}.',
  busy: 'Please stop the current recovery first.',
  folder: 'That is a folder. Please drop the file itself.',
  empty: '{name} is empty, so there is nothing to recover.',
  unreadable: 'I cannot read {name}. It may have been moved or changed, or another program is using it.',
  unsupported: 'This browser cannot run the recovery. A current version of Chrome, Edge, Firefox or Safari can.',
  noEngine: 'The recovery program could not be loaded. Check your connection and reload the page.',
  crashed: 'The recovery program stopped unexpectedly.',
  demo: 'Demonstration “{name}”: everything shown here is made up.',
  big: 'This is a large file ({size}). Keep this tab open and the computer awake.',
  room: 'Your browser may only store about {free} more, which is less than this file. If saving fails, free some disk space.',
  noPlace: 'I could not write to the place you chose, so please save the new file with the button.',
  unsaved: 'You have not saved the last result yet. Go on without it?',

  // running
  loading: 'Loading the recovery program',
  stages: { scan: 'Read', headers: 'Format', size: 'Size', picture: 'Picture', sound: 'Sound', write: 'Save' },
  doing: {
    scan: 'Looking for video and sound',
    headers: 'Working out how the video was packed',
    size: 'Working out the picture size',
    picture: 'Checking the pictures',
    sound: 'Working out the sound',
    write: 'Writing the new file'
  },
  percent: '{n} %',
  cancel: 'Stop',

  // findings
  log: 'Findings',
  sure: { yes: 'Certain', likely: 'Likely', unsure: 'Not sure' },
  keys: { copy: 'Content', container: 'File', camera: 'Camera', output: 'New file', video: 'Video', size: 'Picture size', settings: 'Settings', pictures: 'Pictures', sound: 'Sound', fps: 'Speed', damage: 'Damage' },

  // questions
  dontKnow: "I don't know",
  use: 'Use this',
  yourNumber: 'Your number',

  // result
  status: {
    recovered: ['Your recording is back', 'Play the new file from start to end before you delete the broken one.'],
    partly: ['I got part of it back', 'Not everything could be solved, see below.'],
    identified: ['I know what it is, but could not recover it', ''],
    nothing: ['I found no video or sound in it', 'Another copy, for example straight from the memory card, may contain more.']
  },
  missing: {
    sound: 'The pictures are back, but the new file is silent: I could not solve the sound. Keep the broken file.',
    pictures: 'The sound is back, but I could not solve the pictures. Keep the broken file.'
  },
  download: 'Save {name}',
  saved: 'Saved: {name} ({size})',
  noPlay: 'This browser cannot show this kind of file. A player such as VLC can.',
  report: 'Full report',
  copy: 'Copy',
  copied: 'Copied',
  copyFailed: 'Copying was not allowed. Select the text and copy it.',
  stopped: ['Stopped', 'Your file is unchanged. Nothing was saved.'],
  stoppedSaved: 'The file you saved before is still there, without your last answer.',
  failed: ['Something went wrong', 'Your file is unchanged.'],
  detail: 'Details for a bug report'
};

export const fill = (text, values) => text.replace(/\{(\w+)\}/g, (all, k) => k in values ? values[k] : all);
