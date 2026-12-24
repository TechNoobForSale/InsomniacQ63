| File | Content |
|---|---|
| `ram_results.csv` | every RAM speed tested on the phone |
| `ram_trained_stock.csv` | what the phone trained at its three stock speeds, rank 0, first half: PLL, gate, data latency, timing registers |
| `ram_registers_stock_1866.csv` | all RAM controller and PHY registers of the running phone at stock (6784 words). Offsets repeat per speed set: `+0x600` in DRAMC, `+0x500` in the PHY |
| `cpu_voltage.csv`, `gpu_voltage.csv` | measured voltages |

The timing words `actim0..5` are the registers `0x1022A800` to `0x1022A814`.
