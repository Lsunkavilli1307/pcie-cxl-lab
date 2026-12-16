# Study guide: how to go through this repo

You asked for everything to be built first so you can study it afterwards. The danger
with a finished repo is reading it like a book and remembering little. The plan below
alternates **lesson → code → run → break it → rebuild a piece yourself**. The last step is
what turns this into *your* experience.

Rule for every week: by Friday you should be able to explain that week's topic on a
whiteboard without notes, and you should have changed or added at least one thing in the
code (committed in your own git history).

## Week-by-week (≈12 weeks, 10-12 h/week)

| Week | Lesson | Code | Do |
|---|---|---|---|
| 1 | 01 PCIe architecture | – | answer the lesson questions in writing; set up the machine (`docs/setup.md`), run `make test-all` |
| 2 | 02 config space, BARs | `poc0` all, `poc1/user/pcicfg.c` | decode the config hexdump from POC 0 by hand; exercises 1-2 of POC 0 |
| 3 | 04 interrupts, 05 DMA (first half) | `poc0` again, `poc1/include/vaccel_hw.h` | **rewrite edu_drv.c from memory** in a new file; compare |
| 4 | 05 DMA (rest) | `poc1/qemu/vaccel.c` | add a new opcode to the device (e.g. XOR two buffers) + selftest case |
| 5 | 05 | `poc1/driver/vaccel_drv.c` | trace one job: doorbell → timer → DMA → fence → MSI-X → wake (add `trace_printk`s); POC 1 extension 1 or 3 |
| 6 | 03 enumeration | `poc2` `pci.c` | add another switch level / a second vaccel in QEMU args; make the tree print match |
| 7 | 03, 04 | `poc2` `gic.c`, `main.c` | POC 2 extension 1 (MMU on) or 3 (GICv3 ITS) |
| 8 | 06 RAS | `poc3`, driver error handlers | add one new fault (e.g. completion timeout or DMA to a bad address) end to end |
| 9 | 07 CXL | `poc4` | create a different region (1-way per device, then 2-way); recompute HPAs by hand and check with poison |
| 10 | 07 | `poc4` extensions | events or DCD; read the Linux CXL docs side by side |
| 11 | 08 retimers | `poc5` core + sim | change the channel model, add a fault type, extend the system test |
| 12 | 08 | `poc5` STM32 | bring it up on the Nucleo + BeagleBone; write a bring-up log (problems found, how fixed) |

## Each session
1. Read the lesson section (30-45 min). Write the answers to its questions.
2. Read the code in the order of the POC README "code tour". Put comments in your own words.
3. Run the test; then break something on purpose (remove a barrier, skip `pci_set_master`,
   wrong BAR alignment) and observe the failure. Revert.
4. Implement one small change. Commit with a message explaining *why*.

## Ownership checklist before you put a POC on your resume
- [ ] I can draw the architecture of the POC from memory.
- [ ] I can explain every function in the core files (device model, driver, firmware).
- [ ] I re-implemented at least one central piece myself (e.g. the ring submission, the
      enumeration recursion, the boot policy).
- [ ] I added at least one feature or test that is not in this repo.
- [ ] I can state clearly what is emulated or modelled and what is real.
- [ ] My own commits are in the history.

Interview preparation material: [resume-and-interviews.md](resume-and-interviews.md).
