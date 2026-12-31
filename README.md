# nyonOS

![A unstable not-usable x86_64 hobby OS kernel written from scratch. Boots via Limine on BIOS/UEFI with idk](images/logo.png)

super unstable not usable half-baked shitty x86_64 hobby os

## Features

- **Limine boot protocol** (revision 6) - works on BIOS and UEFI
- **Mutitasking (premitive)** with synchronization too
- **Fat 16 and ext2 filesystem** both read and witre works
- **VGA framebuffer rendering** with 8x16 font (from `kbd` package, GPL-3.0)
- **networking (RTL8139)** i hope it works
- **mlibc ruuning (mlibc port ig?)** its running 
- **Working tiny c compiler,sdl2,lua,gcc,tinygl and buttershcod (the gamemaker things) (i use it to run deltarune with ofc 480 fps (frame per sometimes)) and micropython port!** gotta port even more
- **maybe Working pc speaker,sb16 (cant test) and ac97 dirver**
- **"bash and (user-provided) busybox "** running

## Credits

- **kbd** — 8x16 font data (from the `kbd` package, GPL-2.0-or-later)
- **bash** — the shell (GPL-3.0-or-later)
- **fastfetch** - well worth sayin my agent did the patch file and patch for me (MIT)
- **busybox** — user-provided applets (GPL-2.0-only)
- **nano** — user-provided text editor (GPL-3.0-or-later)
- **runit** — PID 1 init system (Gerrit Pape, BSD-3-Clause), ported in `tools/build_runit.sh`
- **southparkclips37492 on discord** for drawing me an logo!!

## Building

```bash
make run
```

Output: `nyonOS.img` (GPT disk image with Limine bootloader) (also auto run qemu with the rights flag)
`

## Disclaimer

This project uses LLM assistance. Some of the code in this repository was
written by an LLM (an AI coding assistant) rather than by a human.

Roughly 70% of the code is human-written and 30% is LLM-generated.

LLM-generated code has not necessarily been reviewed line by line by a human.
Read it before you rely on it. The project is provided as-is, with no warranty
of any kind.

also sometime stupid llm i try touch my code and make my code stupid too so expect werid things,i did check my code after "stupid" llm touch it but still,be aware of it

and if you think this project is vibecoded,tag me in my discord server and ask me about an random function,i will explain it myself

also i use stupid way to fix things,jk that

## License

GPL-3.0-only (font data from `kbd` package: GPL-2.0-or-later; limine: BSD-2-Clause)

The license covers the LLM-generated portions as well as the human-written ones.
