// Two goroutines take money from an account that has enough for one of them.
//
//	GOOS=linux GOARCH=riscv64 go build -o withdraw examples/go/withdraw.go
//	heisenbox test --env GOMAXPROCS=4 ./withdraw
package main

import (
	"fmt"
	"os"
	"sync"
	"sync/atomic"
)

type account struct{ balance int }

func (a *account) withdraw(amount int) bool {
	if a.balance < amount {
		return false
	}
	a.balance -= amount
	return true
}

func main() {
	a := &account{balance: 100}
	var customers sync.WaitGroup
	var paid atomic.Int64
	for i := 0; i < 2; i++ {
		customers.Add(1)
		go func() {
			defer customers.Done()
			if a.withdraw(80) {
				paid.Add(80)
			}
		}()
	}
	customers.Wait()
	if paid.Load() > 100 {
		fmt.Println("paid", paid.Load(), "out of 100")
		os.Exit(1)
	}
}
