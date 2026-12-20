#ifndef FROND_RITA_INTC_H
#define FROND_RITA_INTC_H

#include <cstdint>

class RitaIntc {
   public:
    uint32_t read(unsigned offset) const;
    void write(unsigned offset, uint32_t value);
    void set(unsigned source, bool level);
    bool irq() const;
    bool fiq() const;
    template <typename A> void archive(A& a) {
        for (auto& bank : banks)
            a.Do32(bank.raw).Do32(bank.enable).Do32(bank.fiq)
                .Do32(bank.priorityLow).Do32(bank.priorityHigh);
    }

   private:
    uint32_t pending(unsigned bank) const;
    struct Bank {
        uint32_t raw = 0, enable = 0, fiq = 0, priorityLow = 0, priorityHigh = 0;
    };
    Bank banks[2];
};

#endif
