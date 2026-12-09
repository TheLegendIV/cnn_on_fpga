#!/usr/bin/env perl
use strict;
use warnings;
use FindBin qw($Bin);

delete $ENV{VERILATOR_BIN};
my $verilator = "$Bin/tools/verilator/verilator/bin/verilator";
exec '/usr/bin/perl', $verilator, @ARGV or die "Could not invoke $verilator: $!";
