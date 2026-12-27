// Starts a test program for the scripts in tests/, which expect one file to run: media_parity.cmd or analysis_dump.cmd.
// The programs know no drive letters: C:\x becomes /x, which is right as long as everything is on the current drive.
import { spawnSync } from 'node:child_process';
import { join } from 'node:path';
const [name, ...args] = process.argv.slice(2).map(a => a.replace(/^[A-Za-z]:(?=[\\/])/, '').replace(/^\\.*/, p => p.replaceAll('\\', '/')));
process.exit(spawnSync(process.execPath, [join(import.meta.dirname, '../../../build_web/tests', name + '.js'), ...args], { stdio: 'inherit' }).status ?? 1);
