# mel.sh ROM SIZE TAG: two melonDS runs on a blank 0xFF save of SIZE bytes
head -c $2 /dev/zero | tr '\0' '\377' > m_$3.sav
for n in 1 2; do ../melon/oracle $1 m_$3.sav 30 2>/dev/null | grep -a -E '^(status|first|second|head|data|wrap|wrap2|cross|prot|unprot|chip|done)' > m_$3.$n.out; cp m_$3.sav m_$3.$n.sav; done
