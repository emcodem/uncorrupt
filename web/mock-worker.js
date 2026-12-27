// Speaks PROTOCOL.md with made-up stories: index.html?mock=clean|questions|tracks|nosound|identified|nothing|error
// &speed=20 shortens the waiting, for tests.
const params = new URLSearchParams(location.search);
const speed = Number(params.get('speed')) || 1;
let current = 0;
let answers = {};
const suggested = {};
let redo = null;

const send = (type, data, transfer = []) => postMessage({ type, ...data }, transfer);
const wait = ms => new Promise(done => setTimeout(done, ms / speed));

function story(id) {
  const step = f => async (...a) => {
    if (id !== current) throw 'replaced';
    await f(...a);
    if (id !== current) throw 'replaced';
  };
  return {
    progress: step(async (stage, seconds, known = true) => {
      for (let i = 0; i <= 10; i++) {
        send('progress', { stage, done: known ? i : 0, total: known ? 10 : 0 });
        await wait(seconds * 100);
      }
    }),
    found: step(async (key, sure, text, value) => { send('found', { key, sure, text, value }); await wait(500); }),
    ask: async q => {
      send('question', q);
      suggested[q.id] = q.suggested;
      if (id !== current) throw 'replaced';
    }
  };
}

// A small beach at dusk. chroma shifts the colours, contrast is how much of the picture is left.
function picture(chroma = 0, contrast = 1) {
  const c = new OffscreenCanvas(480, 270), x = c.getContext('2d');
  const sky = x.createLinearGradient(0, 0, 0, 160);
  sky.addColorStop(0, '#5b8fc0'); sky.addColorStop(1, '#f4d3a4');
  x.fillStyle = sky; x.fillRect(0, 0, 480, 160);
  x.fillStyle = '#fff3cf'; x.beginPath(); x.arc(330, 120, 26, 0, 7); x.fill();
  x.fillStyle = '#5d7a63'; x.beginPath(); x.ellipse(70, 165, 170, 50, 0, 0, 7); x.fill();
  x.fillStyle = '#2f7f8c'; x.fillRect(0, 160, 480, 50);
  x.fillStyle = '#e3c892'; x.fillRect(0, 205, 480, 65);
  x.fillStyle = '#ffffff'; x.beginPath(); x.moveTo(212, 150); x.lineTo(228, 150); x.lineTo(246, 236); x.lineTo(194, 236); x.fill();
  x.fillStyle = '#26323c'; x.fillRect(254, 148, 24, 88);
  x.fillStyle = '#c99272'; for (const cx of [220, 266]) { x.beginPath(); x.arc(cx, 136, 12, 0, 7); x.fill(); }
  const image = x.getImageData(0, 0, 480, 270), d = image.data;
  for (let i = 0; i < d.length; i += 4) {
    d[i] = 128 + (d[i] + chroma * 5 - 128) * contrast;
    d[i + 1] = 128 + (d[i + 1] - chroma * 4 - 128) * contrast;
    d[i + 2] = 128 + (d[i + 2] + chroma * 2 - 128) * contrast;
  }
  return { width: 480, height: 270, rgba: d.buffer };
}

function wav(rate) {
  const n = rate * 2, b = new ArrayBuffer(44 + n * 2), v = new DataView(b);
  const word = (at, s) => [...s].forEach((c, i) => v.setUint8(at + i, c.charCodeAt(0)));
  word(0, 'RIFF'); v.setUint32(4, 36 + n * 2, true); word(8, 'WAVEfmt '); v.setUint32(16, 16, true);
  v.setUint16(20, 1, true); v.setUint16(22, 1, true); v.setUint32(24, rate, true); v.setUint32(28, rate * 2, true);
  v.setUint16(32, 2, true); v.setUint16(34, 16, true); word(36, 'data'); v.setUint32(40, n * 2, true);
  for (let i = 0; i < n; i++) v.setInt16(44 + i * 2, 6000 * Math.sin(i / 48000 * 2764) * Math.exp(-i % (n / 4) / 9000), true);
  return b;
}

const file = (name, mime, data) => { const f = new File([data], name, { type: mime }); return { name, mime, size: f.size, file: f }; };
const report = (status, more) => ({ version: 'mock', status, ...more });

const stories = {
  async clean({ progress, found }) {
    await progress('scan', 2);
    await found('container', 'yes', 'This is an MP4 recording whose index was never written. That happens when a camera loses power before it is stopped.', 'mp4, no moov');
    await found('video', 'yes', 'It contains H.264 video.', 'h264 High@4.0 CABAC');
    await progress('headers', 1.5, false);
    await progress('size', 1.5);
    await found('size', 'yes', 'The pictures are 1920 × 1080, recorded sideways.', { width: 1920, height: 1080, rotate: 90 });
    const p = picture();
    send('preview', { key: 'picture', label: 'First picture', ...p }, [p.rgba]);
    await progress('picture', 2);
    await found('pictures', 'yes', '2,714 pictures decode without a fault.', 2714);
    await progress('sound', 1.5);
    await found('sound', 'yes', 'The sound is AAC, stereo, 48,000 Hz.', { codec: 'aac', channels: 2, rate: 48000 });
    await found('fps', 'yes', 'It runs at 29.97 pictures per second and lasts 1:30.', 29.97);
    await progress('write', 1);
    const sample = await (await fetch('test/sample.webm')).blob();
    send('result', { status: 'recovered', report: report('recovered', { codec: 'h264', width: 1920, height: 1080, fps: 29.97 }), files: [file('recovered.webm', 'video/webm', sample)] });
  },

  async questions({ progress, found, ask }) {
    await progress('scan', 1.5);
    await found('container', 'likely', 'The beginning of the file is missing. What is left looks like the middle of a QuickTime recording.', 'mov, mdat only');
    await found('video', 'yes', 'It contains HEVC (H.265) video.', 'hevc Main');
    await progress('size', 1);
    await found('size', 'yes', 'The pictures are 3840 × 2160.', { width: 3840, height: 2160 });
    const p = picture();
    send('preview', { key: 'picture', label: 'First picture', ...p }, [p.rgba]);
    await progress('picture', 1, false);
    await found('settings', 'unsure', 'One setting for the colours cannot be read from the data.', { chroma_qp: null });
    await ask({
      id: 'q1', topic: 'colour', kind: 'choice', suggested: 0, text: 'Which picture has the right colours?',
      why: 'The colour setting was in the lost part of the file. All three decode without a fault, so only your eyes can tell.',
      options: [-4, 0, 4].map((v, i) => ({ value: v, label: `Picture ${'ABC'[i]}`, detail: `chroma_qp ${v}`, preview: picture(v * 1.6) }))
    });
    await found('settings', answers.q1 == null ? 'unsure' : 'yes', answers.q1 == null ? 'The colours are a guess.' : 'The colours are set as you chose.', { chroma_qp: answers.q1 ?? 0 });
    await progress('sound', 1);
    await found('sound', 'likely', 'The sound is uncompressed. How many channels it has is not written anywhere.', { codec: 'pcm_s16le', channels: 2, rate: 48000 });
    await ask({
      id: 'q2', topic: 'channels', kind: 'choice', suggested: 2, text: 'Do you know how many sound channels it has?',
      why: 'Uncompressed sound does not say. With the wrong number, voices sound too high or too low.',
      options: [{ value: 1, label: 'Mono', detail: 'One microphone', audio: wav(24000) }, { value: 2, label: 'Stereo', detail: 'Left and right', audio: wav(48000) }]
    });
    redo = async s => {
      await s.progress('sound', 1);
      await s.found('sound', 'yes', `The sound is uncompressed with ${answers.q2 ?? 2} channel(s), as you said.`, { codec: 'pcm_s16le', channels: answers.q2 ?? 2 });
      await finish(s);
    };
    const finish = async s => {
      await s.progress('write', 1);
      send('result', { status: 'recovered', report: report('recovered', { set: { chroma_qp: answers.q1 ?? 0 }, channels: answers.q2 ?? 2 }), files: [file('recovered.mkv', 'video/x-matroska', 'made up'), file('audio.wav', 'audio/wav', wav(48000))] });
    };
    await finish({ progress });
  },

  async tracks({ progress, found, ask }) {
    const pcm = { codec: 'pcm_s16le', channels: 1, rate: 48000 };
    const finish = async s => {
      const n = answers.tracks ?? 2;
      await s.found('sound', answers.tracks ? 'yes' : 'likely', `The sound is uncompressed, in ${n} track(s), mono, 48,000 Hz.`, pcm);
      await s.progress('write', 1);
      send('result', { status: 'recovered', report: report('recovered', { audio: pcm, ...n > 1 && { more_audio: Array(n - 1).fill(pcm) } }), files: [file('recovered.mov', 'video/quicktime', 'made up')] });
    };
    redo = finish;
    await progress('scan', 1);
    await found('container', 'yes', 'This is a QuickTime recording that was cut off.', 'mov');
    await found('video', 'yes', 'It contains ProRes video.', 'prores');
    await progress('sound', 1);
    await ask({
      id: 'tracks', topic: 'tracks', kind: 'choice', suggested: 2, text: 'How many sound tracks does it have?',
      why: 'The file no longer says. Separate microphones or languages usually have a track each.',
      options: [{ value: 1, label: 'One' }, { value: 2, label: 'Two' }]
    });
    await finish({ progress, found });
  },

  async nosound({ progress, found, ask }) {
    await progress('scan', 1);
    await found('container', 'yes', 'This is an MP4 recording that was cut off.', 'mp4');
    await found('video', 'yes', 'It contains H.264 video.', 'h264');
    await found('size', 'yes', 'The pictures are 1280 × 720.', { width: 1280, height: 720 });
    const p = picture();
    send('preview', { key: 'picture', label: 'First picture', ...p }, [p.rgba]);
    await progress('picture', 1);
    await found('pictures', 'yes', '812 pictures decode without a fault.', 812);
    await progress('sound', 1.5, false);
    await found('sound', 'unsure', 'Between the pictures there is something that may be sound, but I could not make sense of it.', null);
    await found('fps', 'likely', 'It probably runs at 25 pictures per second.', 25);
    await ask({ id: 'fps', topic: 'fps', kind: 'number', suggested: 25, options: [25, 30].map(v => ({ value: v, label: `${v}` })), text: 'How many pictures per second does it have?', why: 'Without the sound nothing tells the speed.' });
    const finish = async s => {
      await s.progress('write', 1);
      send('result', { status: 'partly', report: report('partly', { fps: answers.fps ?? 25 }), files: [file('recovered.mkv', 'video/x-matroska', 'made up')] });
    };
    redo = finish;
    await finish({ progress });
  },

  async identified({ progress, found }) {
    await progress('scan', 1);
    await found('container', 'yes', 'This is an MP4 recording.', 'mp4');
    await found('camera', 'likely', 'It was probably made by a Sony camera.', 'sony');
    await found('video', 'likely', 'It contains HEVC video with 10 bit colours.', 'hevc Main 4:2:2 10');
    await progress('headers', 2, false);
    await found('settings', 'unsure', 'None of the settings I tried explains the data.', null);
    send('result', { status: 'identified', report: report('identified', { tried: 4096 }), files: [] });
  },

  async nothing({ progress, found }) {
    await progress('scan', 2);
    await found('damage', 'yes', 'Nearly the whole file consists of zeros.', { zeros: 0.998 });
    send('result', { status: 'nothing', report: report('nothing', {}), files: [] });
  },

  async error({ progress, found }) {
    await progress('scan', 1);
    await found('container', 'yes', 'This is an AVI file.', 'avi');
    await progress('headers', 1);
    send('error', { text: 'The recovery stopped at a place in the file that I could not handle.', detail: 'mock: out of bounds at 0x7f31c0 in headers' });
  }
};

const play = f => f().catch(e => { if (e !== 'replaced') send('error', { text: 'The demonstration failed.', detail: String(e) }); });

onmessage = ({ data }) => {
  if (data.type === 'start') {
    answers = {}; redo = null;
    const s = story(++current);
    const name = params.get('mock');
    play(() => (stories[name] ?? stories.clean)(s));
  } else if (data.type === 'answer') {
    const changed = (answers[data.id] ?? suggested[data.id]) !== (data.value ?? suggested[data.id]);
    answers[data.id] = data.value;
    if (redo && changed) {
      const s = story(++current);
      play(() => redo(s));
    }
  } else if (data.type === 'cancel') current++;
};

send('ready', { version: 'mock', formats: ['H.264', 'HEVC', 'ProRes', 'VP9', 'VP8', 'AV1', 'MJPEG', 'MPEG-4 Part 2', 'H.263', 'AAC', 'PCM', 'Apple Lossless', 'AMR', 'QCELP', 'MP3', 'Opus'], hints: ['reference'] });
